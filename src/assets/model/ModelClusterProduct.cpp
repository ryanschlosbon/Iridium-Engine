#include "assets/model/ModelClusterProduct.h"

#include "assets/cooker/CookKey.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "utils/Sha256.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace Iridium {

    namespace {

        // Raw little-endian records are stored and hashed, so the layouts must
        // be fixed and free of padding.
        static_assert(sizeof(ModelClusterBounds) == 20);
        static_assert(sizeof(ModelCluster) == 60);
        static_assert(sizeof(ModelClusterGroup) == 32);
        static_assert(sizeof(ModelClusterNode) == 48);
        static_assert(std::is_trivially_copyable_v<ModelCluster>);
        static_assert(std::is_trivially_copyable_v<ModelClusterGroup>);
        static_assert(std::is_trivially_copyable_v<ModelClusterNode>);
        static_assert(sizeof(CookedModelVertex) == 18 * sizeof(float));

        constexpr std::array<char, 8> kReferenceMagic{ 'I', 'R', 'M', 'C', 'R', 'E', 'F', '1' };
        constexpr std::array<char, 8> kDagMagic{ 'I', 'R', 'M', 'C', 'P', 'A', 'G', '1' };
        constexpr size_t kReferenceRecordSize = 10 * 4 + 64 + 64;
        constexpr size_t kDagHeaderSize = 8 + 16 * 4;
        static_assert(kDagHeaderSize == kModelClusterIndexHeaderBytes);
        static_assert(sizeof(ModelClusterPage) == 32);
        static_assert(std::is_trivially_copyable_v<ModelClusterPage>);
        static_assert(std::is_trivially_copyable_v<GeometryClusterVertex>);

        using PageLocation = ModelClusterPageLocation;
        static_assert(sizeof(PageLocation) == 16);

        // CRC-32C (Castagnoli), bitwise-reflected, table driven.
        uint32_t crc32c(std::span<const std::byte> bytes) {
            static const std::array<uint32_t, 256> table = [] {
                std::array<uint32_t, 256> values{};
                for (uint32_t index = 0; index < 256u; ++index) {
                    uint32_t value = index;
                    for (int bit = 0; bit < 8; ++bit)
                        value = (value >> 1u) ^ ((value & 1u) != 0u ? 0x82f63b78u : 0u);
                    values[index] = value;
                }
                return values;
            }();
            uint32_t crc = 0xffffffffu;
            for (const std::byte byte : bytes)
                crc = table[(crc ^ static_cast<uint32_t>(byte)) & 0xffu] ^ (crc >> 8u);
            return ~crc;
        }

        void codeStream(std::vector<std::byte>& output, const void* elements,
            size_t count, size_t elementSize) {
            const size_t at = output.size();
            output.resize(at + meshopt_encodeVertexBufferBound(count, elementSize));
            // meshoptimizer's vertex codec over fixed-size elements: lossless,
            // pinned to one level and stream version so cooks are stable.
            const size_t size = meshopt_encodeVertexBufferLevel(
                reinterpret_cast<unsigned char*>(output.data() + at), output.size() - at,
                elements, count, elementSize, 2, 1);
            if (size == 0) throw std::runtime_error("Cluster page coding failed.");
            output.resize(at + size);
        }

        bool decodeStream(void* elements, size_t count, size_t elementSize,
            std::span<const std::byte> coded) {
            return meshopt_decodeVertexBuffer(elements, count, elementSize,
                reinterpret_cast<const unsigned char*>(coded.data()), coded.size()) == 0;
        }
        constexpr const char* kClusterImporterId = "iridium.model-cluster-builder";

        template <class T>
        void put(std::vector<std::byte>& output, const T& value) {
            const auto* begin = reinterpret_cast<const std::byte*>(&value);
            output.insert(output.end(), begin, begin + sizeof(T));
        }

        template <class T>
        void putArray(std::vector<std::byte>& output, const std::vector<T>& values) {
            const auto* begin = reinterpret_cast<const std::byte*>(values.data());
            output.insert(output.end(), begin, begin + values.size() * sizeof(T));
        }

        void putText(std::vector<std::byte>& output, std::string_view text) {
            const auto* begin = reinterpret_cast<const std::byte*>(text.data());
            output.insert(output.end(), begin, begin + text.size());
        }

        // One page: three stream sizes, then its clusters, its triangles (as
        // four-byte elements) and its vertices.
        std::vector<std::byte> codePage(const ModelClusterDag& dag,
            const ModelClusterPage& page) {
            std::vector<std::byte> streams[3];
            codeStream(streams[0], dag.clusters.data() + page.firstCluster,
                page.clusterCount, sizeof(ModelCluster));
            std::vector<uint8_t> triangles(size_t{ page.localIndexCount } / 3u * 4u);
            for (size_t triangle = 0; triangle < triangles.size() / 4u; ++triangle) {
                std::memcpy(triangles.data() + triangle * 4u,
                    dag.localIndices.data() + page.firstLocalIndex + triangle * 3u, 3);
            }
            codeStream(streams[1], triangles.data(), triangles.size() / 4u, 4);
            codeStream(streams[2], dag.vertices.data() + page.firstVertex,
                page.vertexCount, sizeof(GeometryClusterVertex));
            std::vector<std::byte> output;
            for (const std::vector<std::byte>& stream : streams)
                put(output, static_cast<uint32_t>(stream.size()));
            for (const std::vector<std::byte>& stream : streams)
                output.insert(output.end(), stream.begin(), stream.end());
            return output;
        }

        // Decodes a page into arrays sized for it (clusterCount clusters,
        // vertexCount vertices, localIndexCount indices).
        bool decodePageInto(ModelCluster* clusters, GeometryClusterVertex* vertices,
            uint8_t* localIndices, const ModelClusterPage& page,
            std::span<const std::byte> coded, std::vector<uint8_t>& triangles) {
            uint32_t sizes[3]{};
            if (coded.size() < sizeof(sizes)) return false;
            std::memcpy(sizes, coded.data(), sizeof(sizes));
            coded = coded.subspan(sizeof(sizes));
            if (uint64_t{ sizes[0] } + sizes[1] + sizes[2] != coded.size() ||
                page.localIndexCount % 3u != 0u) {
                return false;
            }
            triangles.resize(size_t{ page.localIndexCount } / 3u * 4u);
            if (!decodeStream(clusters, page.clusterCount,
                    sizeof(ModelCluster), coded.first(sizes[0])) ||
                !decodeStream(triangles.data(), triangles.size() / 4u, 4,
                    coded.subspan(sizes[0], sizes[1])) ||
                !decodeStream(vertices, page.vertexCount,
                    sizeof(GeometryClusterVertex), coded.subspan(sizes[0] + sizes[1]))) {
                return false;
            }
            for (size_t triangle = 0; triangle < triangles.size() / 4u; ++triangle) {
                std::memcpy(localIndices + triangle * 3u, triangles.data() + triangle * 4u, 3);
            }
            return true;
        }

        bool decodePage(ModelClusterDag& dag, const ModelClusterPage& page,
            std::span<const std::byte> coded) {
            std::vector<uint8_t> scratch;
            return decodePageInto(dag.clusters.data() + page.firstCluster,
                dag.vertices.data() + page.firstVertex,
                dag.localIndices.data() + page.firstLocalIndex, page, coded, scratch);
        }

        struct Reader {
            std::span<const std::byte> bytes;
            size_t offset = 0;

            template <class T>
            bool get(T& value) {
                if (sizeof(T) > bytes.size() - offset) return false;
                std::memcpy(&value, bytes.data() + offset, sizeof(T));
                offset += sizeof(T);
                return true;
            }
            template <class T>
            bool getArray(std::vector<T>& values, size_t count) {
                if (count > (bytes.size() - offset) / sizeof(T)) return false;
                values.resize(count);
                if (count != 0) {
                    std::memcpy(values.data(), bytes.data() + offset, count * sizeof(T));
                }
                offset += count * sizeof(T);
                return true;
            }
            bool getText(std::string& text, size_t size) {
                if (size > bytes.size() - offset) return false;
                text.assign(reinterpret_cast<const char*>(bytes.data() + offset), size);
                offset += size;
                return true;
            }
        };

        void addError(std::vector<CookDiagnostic>& diagnostics, std::string code,
            std::string field, std::string message) {
            diagnostics.push_back(CookDiagnostic{
                .severity = CookDiagnosticSeverity::Error,
                .code = std::move(code),
                .field = std::move(field),
                .message = std::move(message),
            });
        }

        std::vector<std::byte> canonicalSettings(const ModelClusterBuildSettings& settings) {
            std::vector<std::byte> bytes;
            put(bytes, settings.maxTriangles);
            put(bytes, settings.maxVertices);
            put(bytes, settings.hierarchyWidth);
            put(bytes, settings.sloppyFallback);
            put(bytes, settings.sloppyErrorFactor);
            put(bytes, settings.preserveFolds);
            put(bytes, settings.permissive);
            put(bytes, settings.orientToSource);
            put(bytes, settings.updateVertices);
            put(bytes, settings.fallbackTriangleDivisor);
            // Later settings join the key only when they are not at their
            // default, so existing children keep their keys.
            if (settings.preserveCoverage != 0u) put(bytes, settings.preserveCoverage);
            return bytes;
        }
        static_assert(sizeof(ModelClusterBuildSettings) == 11 * sizeof(uint32_t),
            "ModelClusterBuildSettings changed: update canonicalSettings()");

        CookedModelClusterReference describe(const ModelClusterDag& dag,
            const ModelClusterBuildSettings& settings) {
            CookedModelClusterReference reference;
            reference.clusterCount = static_cast<uint32_t>(dag.clusters.size());
            reference.groupCount = static_cast<uint32_t>(dag.groups.size());
            reference.nodeCount = static_cast<uint32_t>(dag.nodes.size());
            reference.levelCount = dag.levelCount;
            reference.vertexCount = static_cast<uint32_t>(dag.vertices.size());
            reference.pageCount = static_cast<uint32_t>(dag.pages.size());
            reference.localIndexCount = static_cast<uint32_t>(dag.localIndices.size());
            reference.maxTriangles = settings.maxTriangles;
            reference.maxVertices = settings.maxVertices;
            return reference;
        }

        const CookSection* findSection(const CookedArtifact& artifact, uint32_t id) {
            const auto found = std::ranges::find(artifact.sections, id, &CookSection::id);
            return found == artifact.sections.end() ? nullptr : &*found;
        }

        // The DAG inside a child blob, when the blob is this primitive's child.
        std::optional<ModelClusterDag> readChild(const CookedArtifactBlob& blob,
            std::string_view cookKey, const AssetGuid& primitiveGuid) {
            const CookedArtifactReadResult artifact =
                readCookedArtifact(blob.bytes, blob.artifactHash);
            if (!artifact.valid() || artifact.artifact->assetGuid != primitiveGuid ||
                artifact.artifact->artifactType != kCookedModelClusterArtifactType ||
                artifact.artifact->artifactSchemaVersion != kCookedModelClusterSchemaVersion ||
                artifact.artifact->cookKey != cookKey ||
                artifact.artifact->sections.size() != 1) {
                return std::nullopt;
            }
            const CookSection* section =
                findSection(*artifact.artifact, kCookedModelClusterSection);
            if (!section || section->schemaVersion != kCookedModelClusterSchemaVersion) {
                return std::nullopt;
            }
            return decodeModelClusterDag(section->bytes);
        }

    } // namespace

    std::vector<std::byte> serializeModelClusterReferences(
        std::span<const CookedModelClusterReference> references) {
        if (references.size() > std::numeric_limits<uint32_t>::max()) {
            throw std::invalid_argument("Too many cluster references.");
        }
        std::vector<std::byte> output;
        putText(output, std::string_view(kReferenceMagic.data(), kReferenceMagic.size()));
        put(output, kCookedModelClusterReferenceSectionSchemaVersion);
        put(output, static_cast<uint32_t>(references.size()));
        for (const CookedModelClusterReference& reference : references) {
            if (!isCookKeyText(reference.cookKey) || !isCookKeyText(reference.artifactHash)) {
                throw std::invalid_argument("Cluster reference keys are malformed.");
            }
            for (const uint32_t value : { reference.primitiveIndex, reference.clusterCount,
                     reference.groupCount, reference.nodeCount, reference.levelCount,
                     reference.vertexCount, reference.localIndexCount,
                     reference.maxTriangles, reference.maxVertices, reference.pageCount }) {
                put(output, value);
            }
            putText(output, reference.cookKey);
            putText(output, reference.artifactHash);
        }
        return output;
    }

    std::optional<std::vector<CookedModelClusterReference>> readModelClusterReferences(
        std::span<const std::byte> bytes, std::vector<CookDiagnostic>& diagnostics) {
        Reader reader{ bytes };
        std::string magic;
        uint32_t schema = 0;
        uint32_t count = 0;
        if (!reader.getText(magic, kReferenceMagic.size()) ||
            magic != std::string_view(kReferenceMagic.data(), kReferenceMagic.size()) ||
            !reader.get(schema) || !reader.get(count) ||
            schema != kCookedModelClusterReferenceSectionSchemaVersion) {
            addError(diagnostics, "MODEL_CLUSTER_REFERENCE_HEADER", "/cluster_references",
                "Cooked model cluster-reference section header is invalid.");
            return std::nullopt;
        }
        if (count != (bytes.size() - reader.offset) / kReferenceRecordSize ||
            (bytes.size() - reader.offset) % kReferenceRecordSize != 0) {
            addError(diagnostics, "MODEL_CLUSTER_REFERENCE_RECORD", "/cluster_references",
                "Cluster-reference section size does not match its record count.");
            return std::nullopt;
        }
        std::vector<CookedModelClusterReference> references(count);
        for (uint32_t index = 0; index < count; ++index) {
            CookedModelClusterReference& reference = references[index];
            for (uint32_t* value : { &reference.primitiveIndex, &reference.clusterCount,
                     &reference.groupCount, &reference.nodeCount, &reference.levelCount,
                     &reference.vertexCount, &reference.localIndexCount,
                     &reference.maxTriangles, &reference.maxVertices, &reference.pageCount }) {
                (void)reader.get(*value);
            }
            (void)reader.getText(reference.cookKey, 64);
            (void)reader.getText(reference.artifactHash, 64);
            if (!isCookKeyText(reference.cookKey) || !isCookKeyText(reference.artifactHash)) {
                addError(diagnostics, "MODEL_CLUSTER_REFERENCE_RECORD",
                    "/cluster_references/" + std::to_string(index),
                    "Cluster reference keys are malformed.");
                return std::nullopt;
            }
        }
        return references;
    }

    std::vector<std::byte> encodeModelClusterDag(const ModelClusterDag& dag) {
        std::vector<std::byte> coded;
        std::vector<PageLocation> locations;
        locations.reserve(dag.pages.size());
        for (const ModelClusterPage& page : dag.pages) {
            const std::vector<std::byte> bytes = codePage(dag, page);
            if (coded.size() + bytes.size() > std::numeric_limits<uint32_t>::max()) {
                throw std::length_error("Cluster pages of one primitive exceed 4 GiB.");
            }
            locations.push_back({ static_cast<uint32_t>(coded.size()),
                static_cast<uint32_t>(bytes.size()), crc32c(bytes), 0u });
            coded.insert(coded.end(), bytes.begin(), bytes.end());
        }
        // Each page's parents: the other pages holding a cluster that refines
        // to one of its groups. A page may be resident only with them.
        std::vector<uint32_t> groupPage(dag.groups.size(), 0u);
        for (uint32_t page = 0; page < dag.pages.size(); ++page) {
            for (uint32_t item = 0; item < dag.pages[page].groupCount; ++item)
                groupPage[dag.pages[page].firstGroup + item] = page;
        }
        std::vector<std::vector<uint32_t>> parentLists(dag.pages.size());
        for (const ModelCluster& cluster : dag.clusters) {
            if (cluster.refinedGroup == kNoModelClusterGroup) continue;
            const uint32_t page = groupPage[cluster.group];
            const uint32_t refined = groupPage[cluster.refinedGroup];
            if (page != refined) parentLists[refined].push_back(page);
        }
        std::vector<uint32_t> parentOffsets{ 0u };
        std::vector<uint32_t> parents;
        for (std::vector<uint32_t>& list : parentLists) {
            std::ranges::sort(list);
            list.erase(std::unique(list.begin(), list.end()), list.end());
            parents.insert(parents.end(), list.begin(), list.end());
            parentOffsets.push_back(static_cast<uint32_t>(parents.size()));
        }
        // The fallback mesh, coded as the pages are.
        std::vector<std::byte> fallbackVertexStream;
        std::vector<std::byte> fallbackIndexStream;
        if (!dag.fallbackIndices.empty()) {
            codeStream(fallbackVertexStream, dag.fallbackVertices.data(),
                dag.fallbackVertices.size(), sizeof(CookedModelVertex));
            codeStream(fallbackIndexStream, dag.fallbackIndices.data(),
                dag.fallbackIndices.size(), sizeof(uint32_t));
        }
        std::vector<std::byte> output;
        output.reserve(kDagHeaderSize + dag.groups.size() * sizeof(ModelClusterGroup) +
            dag.nodes.size() * sizeof(ModelClusterNode) +
            dag.pages.size() * (sizeof(ModelClusterPage) + sizeof(PageLocation)) +
            coded.size());
        putText(output, std::string_view(kDagMagic.data(), kDagMagic.size()));
        put(output, kCookedModelClusterSchemaVersion);
        put(output, dag.levelCount);
        put(output, static_cast<uint32_t>(dag.clusters.size()));
        put(output, static_cast<uint32_t>(dag.groups.size()));
        put(output, static_cast<uint32_t>(dag.nodes.size()));
        put(output, static_cast<uint32_t>(dag.pages.size()));
        put(output, static_cast<uint32_t>(dag.vertices.size()));
        put(output, static_cast<uint32_t>(dag.localIndices.size()));
        put(output, kModelClusterPageBytes);
        put(output, kModelClusterRootPageBytes);
        put(output, static_cast<uint32_t>(parents.size()));
        put(output, static_cast<uint32_t>(dag.fallbackVertices.size()));
        put(output, static_cast<uint32_t>(dag.fallbackIndices.size()));
        put(output, static_cast<uint32_t>(fallbackVertexStream.size()));
        put(output, static_cast<uint32_t>(fallbackIndexStream.size()));
        // The index's CRC-32C, filled in below.
        const size_t checksumAt = output.size();
        put(output, uint32_t{ 0 });
        putArray(output, dag.groups);
        putArray(output, dag.nodes);
        for (size_t index = 0; index < dag.pages.size(); ++index) {
            put(output, dag.pages[index]);
            put(output, locations[index]);
        }
        putArray(output, parentOffsets);
        putArray(output, parents);
        output.insert(output.end(), fallbackVertexStream.begin(), fallbackVertexStream.end());
        output.insert(output.end(), fallbackIndexStream.begin(), fallbackIndexStream.end());
        const uint32_t indexChecksum =
            crc32c(std::span(output).subspan(kDagHeaderSize));
        std::memcpy(output.data() + checksumAt, &indexChecksum, sizeof(indexChecksum));
        output.insert(output.end(), coded.begin(), coded.end());
        return output;
    }

    bool isValidModelClusterDag(const ModelClusterDag& dag) noexcept {
        if (dag.clusters.empty() || dag.groups.empty() || dag.pages.empty() ||
            dag.levelCount == 0 || dag.nodes.size() < dag.levelCount) {
            return false;
        }
        // Everything is stored in page order with no gaps.
        uint64_t nextGroup = 0, nextCluster = 0, nextVertex = 0, nextIndex = 0;
        for (const ModelClusterPage& page : dag.pages) {
            if (page.groupCount == 0 || page.firstGroup != nextGroup ||
                page.firstCluster != nextCluster || page.firstVertex != nextVertex ||
                page.firstLocalIndex != nextIndex ||
                modelClusterPageGpuBytes(page.clusterCount, page.localIndexCount,
                    page.vertexCount) > kModelClusterPageBytes) {
                return false;
            }
            nextGroup += page.groupCount;
            nextCluster += page.clusterCount;
            nextVertex += page.vertexCount;
            nextIndex += page.localIndexCount;
        }
        if (nextGroup != dag.groups.size() || nextCluster != dag.clusters.size() ||
            nextVertex != dag.vertices.size() || nextIndex != dag.localIndices.size()) {
            return false;
        }
        nextCluster = 0;
        uint32_t depth = dag.levelCount;
        for (const ModelClusterGroup& group : dag.groups) {
            // Coarsest level first.
            if (group.depth >= dag.levelCount || group.depth > depth ||
                group.clusterCount == 0 || group.firstCluster != nextCluster ||
                group.clusterCount > dag.clusters.size() - group.firstCluster) {
                return false;
            }
            depth = group.depth;
            nextCluster += group.clusterCount;
        }
        if (nextCluster != dag.clusters.size()) return false;
        for (const ModelClusterPage& page : dag.pages) {
            const ModelClusterGroup& last = dag.groups[page.firstGroup + page.groupCount - 1u];
            if (dag.groups[page.firstGroup].firstCluster != page.firstCluster ||
                last.firstCluster + last.clusterCount != page.firstCluster + page.clusterCount) {
                return false;
            }
        }
        nextVertex = 0;
        nextIndex = 0;
        for (size_t index = 0; index < dag.clusters.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            if (cluster.group >= dag.groups.size() ||
                (cluster.refinedGroup != kNoModelClusterGroup &&
                    cluster.refinedGroup >= dag.groups.size()) ||
                cluster.triangleCount == 0 ||
                cluster.triangleCount > kModelClusterMaxTriangles ||
                cluster.vertexCount == 0 || cluster.vertexCount > kModelClusterMaxVertices ||
                cluster.firstVertex != nextVertex || cluster.firstLocalIndex != nextIndex ||
                cluster.vertexCount > dag.vertices.size() - cluster.firstVertex ||
                cluster.triangleCount * 3u > dag.localIndices.size() - cluster.firstLocalIndex) {
                return false;
            }
            nextVertex += cluster.vertexCount;
            nextIndex += cluster.triangleCount * 3u;
            const ModelClusterGroup& group = dag.groups[cluster.group];
            if (index < group.firstCluster || index >= group.firstCluster + group.clusterCount) {
                return false;
            }
            for (uint32_t item = 0; item < cluster.triangleCount * 3u; ++item) {
                if (dag.localIndices[cluster.firstLocalIndex + item] >= cluster.vertexCount) {
                    return false;
                }
            }
        }
        for (const ModelClusterNode& node : dag.nodes) {
            if (node.group != kNoModelClusterGroup) {
                if (node.group >= dag.groups.size()) return false;
                continue;
            }
            if (node.firstChild > dag.nodes.size() ||
                node.childCount > dag.nodes.size() - node.firstChild) {
                return false;
            }
        }
        return true;
    }

    std::optional<uint64_t> modelClusterIndexBytes(std::span<const std::byte> header) {
        Reader reader{ header };
        std::string magic;
        uint32_t fields[16]{};
        if (!reader.getText(magic, kDagMagic.size()) ||
            magic != std::string_view(kDagMagic.data(), kDagMagic.size())) {
            return std::nullopt;
        }
        for (uint32_t& field : fields) {
            if (!reader.get(field)) return std::nullopt;
        }
        // schema, levels, clusters, groups, nodes, pages, vertices, indices,
        // page bytes, root page bytes, parents, fallback vertices, fallback
        // indices, fallback vertex bytes, fallback index bytes, checksum.
        if (fields[0] != kCookedModelClusterSchemaVersion) return std::nullopt;
        return uint64_t{ kDagHeaderSize } +
            uint64_t{ fields[3] } * sizeof(ModelClusterGroup) +
            uint64_t{ fields[4] } * sizeof(ModelClusterNode) +
            uint64_t{ fields[5] } * (sizeof(ModelClusterPage) + sizeof(PageLocation)) +
            (uint64_t{ fields[5] } + 1u + fields[10]) * sizeof(uint32_t) +
            fields[13] + fields[14];
    }

    std::optional<ModelClusterIndex> readModelClusterIndex(std::span<const std::byte> bytes,
        uint64_t payloadBytes) {
        if (payloadBytes == 0) payloadBytes = bytes.size();
        const std::optional<uint64_t> indexBytes = modelClusterIndexBytes(bytes);
        if (!indexBytes || *indexBytes > bytes.size() || *indexBytes > payloadBytes)
            return std::nullopt;
        Reader reader{ bytes.first(static_cast<size_t>(*indexBytes)) };
        std::string magic;
        uint32_t schema = 0;
        uint32_t groupCount = 0, nodeCount = 0, pageCount = 0;
        uint32_t pageBytes = 0, rootPageBytes = 0, parentCount = 0;
        uint32_t fallbackVertexCount = 0, fallbackIndexCount = 0;
        uint32_t fallbackVertexBytes = 0, fallbackIndexBytes = 0, indexChecksum = 0;
        ModelClusterIndex index;
        if (!reader.getText(magic, kDagMagic.size()) ||
            magic != std::string_view(kDagMagic.data(), kDagMagic.size()) ||
            !reader.get(schema) || schema != kCookedModelClusterSchemaVersion ||
            !reader.get(index.levelCount) || !reader.get(index.clusterCount) ||
            !reader.get(groupCount) || !reader.get(nodeCount) || !reader.get(pageCount) ||
            !reader.get(index.vertexCount) || !reader.get(index.localIndexCount) ||
            !reader.get(pageBytes) || !reader.get(rootPageBytes) ||
            !reader.get(parentCount) || !reader.get(fallbackVertexCount) ||
            !reader.get(fallbackIndexCount) || !reader.get(fallbackVertexBytes) ||
            !reader.get(fallbackIndexBytes) || !reader.get(indexChecksum) ||
            // The index is checked as a whole before any of it is used.
            crc32c(bytes.subspan(kDagHeaderSize,
                static_cast<size_t>(*indexBytes) - kDagHeaderSize)) != indexChecksum ||
            pageBytes != kModelClusterPageBytes ||
            rootPageBytes != kModelClusterRootPageBytes ||
            !reader.getArray(index.groups, groupCount) ||
            !reader.getArray(index.nodes, nodeCount) ||
            pageCount > (reader.bytes.size() - reader.offset) /
                (sizeof(ModelClusterPage) + sizeof(PageLocation))) {
            return std::nullopt;
        }
        index.locations.resize(pageCount);
        index.pages.resize(pageCount);
        for (uint32_t page = 0; page < pageCount; ++page) {
            if (!reader.get(index.pages[page]) || !reader.get(index.locations[page]))
                return std::nullopt;
        }
        if (!reader.getArray(index.parentOffsets, size_t{ pageCount } + 1u) ||
            !reader.getArray(index.parents, parentCount) ||
            index.parentOffsets.front() != 0u || index.parentOffsets.back() != parentCount) {
            return std::nullopt;
        }
        for (uint32_t page = 0; page < pageCount; ++page) {
            if (index.parentOffsets[page] > index.parentOffsets[page + 1u]) return std::nullopt;
            // A parent holds coarser clusters, so it is an earlier page.
            for (uint32_t item = index.parentOffsets[page];
                    item < index.parentOffsets[page + 1u]; ++item) {
                if (index.parents[item] >= page) return std::nullopt;
            }
        }
        // The fallback mesh: bounded by its coded size before it is decoded.
        if (uint64_t{ fallbackVertexBytes } + fallbackIndexBytes !=
                reader.bytes.size() - reader.offset ||
            fallbackIndexCount % 3u != 0u ||
            (fallbackIndexCount == 0u) != (fallbackVertexCount == 0u) ||
            // The fallback is a welded cut of the clusters.
            fallbackVertexCount > index.vertexCount ||
            fallbackIndexCount > index.localIndexCount) {
            return std::nullopt;
        }
        if (fallbackIndexCount != 0u) {
            index.fallbackVertices.resize(fallbackVertexCount);
            index.fallbackIndices.resize(fallbackIndexCount);
            if (!decodeStream(index.fallbackVertices.data(), fallbackVertexCount,
                    sizeof(CookedModelVertex),
                    bytes.subspan(reader.offset, fallbackVertexBytes)) ||
                !decodeStream(index.fallbackIndices.data(), fallbackIndexCount,
                    sizeof(uint32_t), bytes.subspan(reader.offset + fallbackVertexBytes,
                        fallbackIndexBytes))) {
                return std::nullopt;
            }
            for (const uint32_t corner : index.fallbackIndices) {
                if (corner >= fallbackVertexCount) return std::nullopt;
            }
        }
        reader.offset += size_t{ fallbackVertexBytes } + fallbackIndexBytes;
        index.codedOffset = reader.offset;
        const uint64_t codedSize = payloadBytes - reader.offset;
        // The counts bound what a page may write before anything is decoded,
        // and the pages cover everything in order with no gaps.
        uint64_t nextGroup = 0, nextCluster = 0, nextVertex = 0, nextIndex = 0, nextCoded = 0;
        for (uint32_t item = 0; item < pageCount; ++item) {
            const ModelClusterPage& page = index.pages[item];
            if (page.firstGroup != nextGroup || page.firstCluster != nextCluster ||
                page.firstVertex != nextVertex || page.firstLocalIndex != nextIndex ||
                index.locations[item].offset != nextCoded || page.groupCount == 0 ||
                page.clusterCount == 0 || page.vertexCount == 0 ||
                page.localIndexCount == 0 ||
                modelClusterPageGpuBytes(page.clusterCount, page.localIndexCount,
                    page.vertexCount) > kModelClusterPageBytes) {
                return std::nullopt;
            }
            nextGroup += page.groupCount;
            nextCluster += page.clusterCount;
            nextVertex += page.vertexCount;
            nextIndex += page.localIndexCount;
            nextCoded += index.locations[item].size;
        }
        if (pageCount == 0 || nextGroup != groupCount || nextCluster != index.clusterCount ||
            nextVertex != index.vertexCount || nextIndex != index.localIndexCount ||
            nextCoded != codedSize || index.levelCount == 0 || nodeCount < index.levelCount) {
            return std::nullopt;
        }
        // Groups: coarsest level first, clusters in order, whole groups per page.
        nextCluster = 0;
        uint32_t depth = index.levelCount;
        for (const ModelClusterGroup& group : index.groups) {
            if (group.depth >= index.levelCount || group.depth > depth ||
                group.clusterCount == 0 || group.firstCluster != nextCluster) {
                return std::nullopt;
            }
            depth = group.depth;
            nextCluster += group.clusterCount;
        }
        if (nextCluster != index.clusterCount) return std::nullopt;
        for (const ModelClusterPage& page : index.pages) {
            const ModelClusterGroup& last =
                index.groups[page.firstGroup + page.groupCount - 1u];
            if (index.groups[page.firstGroup].firstCluster != page.firstCluster ||
                last.firstCluster + last.clusterCount != page.firstCluster + page.clusterCount) {
                return std::nullopt;
            }
        }
        for (const ModelClusterNode& node : index.nodes) {
            if (node.group != kNoModelClusterGroup) {
                if (node.group >= groupCount) return std::nullopt;
            } else if (node.firstChild > nodeCount ||
                    node.childCount > nodeCount - node.firstChild) {
                return std::nullopt;
            }
        }
        return index;
    }

    bool decodeModelClusterPage(const ModelClusterIndex& index, uint32_t pageIndex,
        std::span<const std::byte> coded, ModelClusterPageData& data) {
        if (pageIndex >= index.pages.size()) return false;
        const ModelClusterPage& page = index.pages[pageIndex];
        if (coded.size() != index.locations[pageIndex].size ||
            crc32c(coded) != index.locations[pageIndex].checksum) {
            return false;
        }
        data.clusters.resize(page.clusterCount);
        data.vertices.resize(page.vertexCount);
        data.localIndices.resize(page.localIndexCount);
        if (!decodePageInto(data.clusters.data(), data.vertices.data(),
                data.localIndices.data(), page, coded, data.scratch)) {
            return false;
        }
        // Every cluster lies in the page, in order, and names valid groups.
        uint64_t nextVertex = page.firstVertex;
        uint64_t nextIndex = page.firstLocalIndex;
        for (uint32_t item = 0; item < page.clusterCount; ++item) {
            const ModelCluster& cluster = data.clusters[item];
            if (cluster.group < page.firstGroup ||
                cluster.group >= page.firstGroup + page.groupCount ||
                (cluster.refinedGroup != kNoModelClusterGroup &&
                    cluster.refinedGroup >= index.groups.size()) ||
                cluster.triangleCount == 0 ||
                cluster.triangleCount > kModelClusterMaxTriangles ||
                cluster.vertexCount == 0 || cluster.vertexCount > kModelClusterMaxVertices ||
                cluster.firstVertex != nextVertex || cluster.firstLocalIndex != nextIndex) {
                return false;
            }
            const ModelClusterGroup& group = index.groups[cluster.group];
            const uint32_t clusterIndex = page.firstCluster + item;
            if (clusterIndex < group.firstCluster ||
                clusterIndex >= group.firstCluster + group.clusterCount) {
                return false;
            }
            nextVertex += cluster.vertexCount;
            nextIndex += cluster.triangleCount * 3u;
            if (nextVertex > uint64_t{ page.firstVertex } + page.vertexCount ||
                nextIndex > uint64_t{ page.firstLocalIndex } + page.localIndexCount) {
                return false;
            }
            const uint8_t* const local = data.localIndices.data() +
                (cluster.firstLocalIndex - page.firstLocalIndex);
            for (uint32_t corner = 0; corner < cluster.triangleCount * 3u; ++corner) {
                if (local[corner] >= cluster.vertexCount) return false;
            }
        }
        return nextVertex == uint64_t{ page.firstVertex } + page.vertexCount &&
            nextIndex == uint64_t{ page.firstLocalIndex } + page.localIndexCount;
    }

    std::optional<ModelClusterDag> decodeModelClusterDag(std::span<const std::byte> bytes) {
        std::optional<ModelClusterIndex> index = readModelClusterIndex(bytes);
        if (!index) return std::nullopt;
        ModelClusterDag dag;
        dag.levelCount = index->levelCount;
        dag.groups = std::move(index->groups);
        dag.nodes = std::move(index->nodes);
        dag.pages = std::move(index->pages);
        dag.fallbackVertices = std::move(index->fallbackVertices);
        dag.fallbackIndices = std::move(index->fallbackIndices);
        dag.clusters.resize(index->clusterCount);
        dag.vertices.resize(index->vertexCount);
        dag.localIndices.resize(index->localIndexCount);
        const std::span<const std::byte> coded = bytes.subspan(index->codedOffset);
        for (size_t item = 0; item < dag.pages.size(); ++item) {
            const std::span<const std::byte> page =
                coded.subspan(index->locations[item].offset, index->locations[item].size);
            if (crc32c(page) != index->locations[item].checksum ||
                !decodePage(dag, dag.pages[item], page)) {
                return std::nullopt;
            }
        }
        if (!isValidModelClusterDag(dag)) return std::nullopt;
        return dag;
    }

    std::string modelClusterCookKey(const AssetGuid& primitiveGuid,
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelClusterBuildSettings& settings, const CookTarget& target) {
        const std::vector<std::byte> settingsBytes = canonicalSettings(settings);
        return calculateCookKey({
            .assetGuid = primitiveGuid,
            .importerId = kClusterImporterId,
            .importerImplementationVersion = ModelClusterBuilderAbiVersion,
            .settingsSchemaVersion = 1,
            .canonicalSettings = settingsBytes,
            .sourceContentHash = sha256(std::as_bytes(vertices)) + ":" +
                sha256(std::as_bytes(localTriangleIndices)),
            .dependencies = {},
            .target = target,
            .cookerFeatureVersion = "model-clusters-v6",
        });
    }

    ModelClusterChildResult buildModelClusterChild(DerivedDataCache* cache,
        const CookTarget& target, const AssetGuid& primitiveGuid,
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelClusterBuildSettings& settings, std::stop_token stopToken,
        std::vector<ModelClusterCutLevel>* cutLevels) {
        ModelClusterChildResult result;
        const std::string cookKey = modelClusterCookKey(primitiveGuid, vertices,
            localTriangleIndices, settings, target);
        if (cache) {
            DdcReadResult cached = cache->read(cookKey);
            if (cached.status == DdcLookupStatus::Hit && cached.blob) {
                if (const std::optional<ModelClusterDag> dag = readChild(*cached.blob,
                        cookKey, primitiveGuid)) {
                    result.reference = describe(*dag, settings);
                    result.reference.cookKey = cookKey;
                    result.reference.artifactHash = cached.blob->artifactHash;
                    result.child = CookChildArtifact{
                        .cookKey = cookKey,
                        .artifactHash = std::move(cached.blob->artifactHash),
                        .bytes = std::move(cached.blob->bytes),
                        .alreadyStored = true,
                    };
                    result.cacheHit = true;
                    if (cutLevels) *cutLevels = buildModelClusterCutLevels(*dag);
                    return result;
                }
            }
        }
        const ModelClusterDag dag =
            buildModelClusterDag(vertices, localTriangleIndices, settings, stopToken);
        if (dag.clusters.empty()) return result;
        if (!isValidModelClusterDag(dag)) {
            throw std::runtime_error("Cluster builder produced an invalid DAG.");
        }
        CookedArtifactBlob blob = serializeCookedArtifact({
            .assetGuid = primitiveGuid,
            .artifactType = kCookedModelClusterArtifactType,
            .artifactSchemaVersion = kCookedModelClusterSchemaVersion,
            .target = target,
            .cookKey = cookKey,
            .dependencies = {},
            .sections = { CookSection{
                .id = kCookedModelClusterSection,
                .schemaVersion = kCookedModelClusterSchemaVersion,
                .alignment = 4,
                .bytes = encodeModelClusterDag(dag),
            } },
        });
        result.reference = describe(dag, settings);
        result.reference.cookKey = cookKey;
        result.reference.artifactHash = blob.artifactHash;
        result.child = CookChildArtifact{
            .cookKey = cookKey,
            .artifactHash = std::move(blob.artifactHash),
            .bytes = std::move(blob.bytes),
            .alreadyStored = false,
        };
        if (cutLevels) *cutLevels = buildModelClusterCutLevels(dag);
        return result;
    }

    std::optional<ModelClusterFileSource> openModelClusterFile(
        const CookedModelClusterReference& reference,
        const CookedArtifactResolver* resolver) {
        const std::optional<std::filesystem::path> path =
            resolver ? resolver->artifactPath(reference.cookKey) : std::nullopt;
        if (!path) return std::nullopt;
        const std::optional<CookedArtifactSectionLocation> section =
            locateCookedArtifactSection(*path, reference.cookKey, kCookedModelClusterSection);
        if (!section || section->schemaVersion != kCookedModelClusterSchemaVersion ||
            section->artifactSchemaVersion != kCookedModelClusterSchemaVersion ||
            section->size < kModelClusterIndexHeaderBytes) {
            return std::nullopt;
        }
        std::ifstream input(*path, std::ios::binary);
        std::vector<std::byte> bytes(kModelClusterIndexHeaderBytes);
        input.seekg(static_cast<std::streamoff>(section->offset));
        if (!input || !input.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()))) {
            return std::nullopt;
        }
        const std::optional<uint64_t> indexBytes = modelClusterIndexBytes(bytes);
        if (!indexBytes || *indexBytes > section->size) return std::nullopt;
        bytes.resize(static_cast<size_t>(*indexBytes));
        if (!input.read(reinterpret_cast<char*>(bytes.data() + kModelClusterIndexHeaderBytes),
                static_cast<std::streamsize>(bytes.size() - kModelClusterIndexHeaderBytes))) {
            return std::nullopt;
        }
        std::optional<ModelClusterIndex> index = readModelClusterIndex(bytes, section->size);
        if (!index || index->clusterCount != reference.clusterCount ||
            index->pages.size() != reference.pageCount) {
            return std::nullopt;
        }
        return ModelClusterFileSource{ *path, section->offset, std::move(*index) };
    }

    bool readModelClusterPageBytes(const std::filesystem::path& path,
        uint64_t payloadOffset, const ModelClusterIndex& index, uint32_t page,
        std::vector<std::byte>& coded) {
        std::ifstream input(path, std::ios::binary);
        return readModelClusterPageBytes(input, payloadOffset, index, page, coded);
    }

    bool readModelClusterPageBytes(std::ifstream& input,
        uint64_t payloadOffset, const ModelClusterIndex& index, uint32_t page,
        std::vector<std::byte>& coded) {
        if (page >= index.locations.size()) return false;
        const ModelClusterPageLocation& location = index.locations[page];
        input.clear();
        coded.resize(location.size);
        input.seekg(static_cast<std::streamoff>(
            payloadOffset + index.codedOffset + location.offset));
        return input && input.read(reinterpret_cast<char*>(coded.data()),
            static_cast<std::streamsize>(coded.size()));
    }

    std::optional<std::vector<std::byte>> resolveModelClusterSection(
        const CookedModelClusterReference& reference,
        const CookedModelPrimitive& primitive, const CookedArtifactResolver* resolver,
        std::vector<CookDiagnostic>& diagnostics) {
        const std::string field = "/cluster_references/" +
            std::to_string(reference.primitiveIndex);
        std::optional<CookedArtifactBlob> blob =
            resolver ? resolver->resolve(reference.cookKey) : std::nullopt;
        if (!blob) {
            addError(diagnostics, "MODEL_CLUSTER_CHILD_MISSING", field,
                "Cluster child " + reference.cookKey + " is not available" +
                    (resolver ? "." : " (no resolver)."));
            return std::nullopt;
        }
        if (blob->artifactHash != reference.artifactHash) {
            addError(diagnostics, "MODEL_CLUSTER_CHILD_HASH", field,
                "Cluster child artifact hash does not match its parent reference.");
            return std::nullopt;
        }
        CookedArtifactReadResult artifact = readCookedArtifact(blob->bytes, blob->artifactHash);
        if (!artifact.valid() || artifact.artifact->assetGuid != primitive.primitiveGuid ||
            artifact.artifact->artifactType != kCookedModelClusterArtifactType ||
            artifact.artifact->artifactSchemaVersion != kCookedModelClusterSchemaVersion ||
            artifact.artifact->cookKey != reference.cookKey ||
            artifact.artifact->sections.size() != 1 ||
            artifact.artifact->sections.front().id != kCookedModelClusterSection ||
            artifact.artifact->sections.front().schemaVersion !=
                kCookedModelClusterSchemaVersion) {
            addError(diagnostics, "MODEL_CLUSTER_CHILD_INVALID", field,
                "Cluster child does not match its parent reference.");
            return std::nullopt;
        }
        return std::move(artifact.artifact->sections.front().bytes);
    }

    std::optional<ModelClusterDag> resolveModelClusterDag(
        const CookedModelClusterReference& reference,
        const CookedModelPrimitive& primitive, const CookedArtifactResolver* resolver,
        std::vector<CookDiagnostic>& diagnostics) {
        const std::string field = "/cluster_references/" +
            std::to_string(reference.primitiveIndex);
        std::optional<CookedArtifactBlob> blob =
            resolver ? resolver->resolve(reference.cookKey) : std::nullopt;
        if (!blob) {
            addError(diagnostics, "MODEL_CLUSTER_CHILD_MISSING", field,
                "Cluster child " + reference.cookKey + " is not available" +
                    (resolver ? "." : " (no resolver)."));
            return std::nullopt;
        }
        if (blob->artifactHash != reference.artifactHash) {
            addError(diagnostics, "MODEL_CLUSTER_CHILD_HASH", field,
                "Cluster child artifact hash does not match its parent reference.");
            return std::nullopt;
        }
        std::optional<ModelClusterDag> dag = readChild(*blob, reference.cookKey,
            primitive.primitiveGuid);
        if (!dag || dag->clusters.size() != reference.clusterCount ||
            dag->groups.size() != reference.groupCount ||
            dag->nodes.size() != reference.nodeCount ||
            dag->levelCount != reference.levelCount ||
            dag->vertices.size() != reference.vertexCount ||
            dag->pages.size() != reference.pageCount ||
            dag->localIndices.size() != reference.localIndexCount) {
            addError(diagnostics, "MODEL_CLUSTER_CHILD_INVALID", field,
                "Cluster child does not match its parent reference.");
            return std::nullopt;
        }
        return dag;
    }

} // namespace Iridium
