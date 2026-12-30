#include "assets/model/ModelClusterProduct.h"

#include "assets/cooker/CookKey.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "utils/Sha256.h"

#include <algorithm>
#include <array>
#include <cstring>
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
        constexpr std::array<char, 8> kDagMagic{ 'I', 'R', 'M', 'C', 'D', 'A', 'G', '1' };
        constexpr size_t kReferenceRecordSize = 9 * 4 + 64 + 64;
        constexpr size_t kDagHeaderSize = 8 + 7 * 4;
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
            return bytes;
        }
        static_assert(sizeof(ModelClusterBuildSettings) == 8 * sizeof(uint32_t),
            "ModelClusterBuildSettings changed: update canonicalSettings()");

        CookedModelClusterReference describe(const ModelClusterDag& dag,
            const ModelClusterBuildSettings& settings) {
            CookedModelClusterReference reference;
            reference.clusterCount = static_cast<uint32_t>(dag.clusters.size());
            reference.groupCount = static_cast<uint32_t>(dag.groups.size());
            reference.nodeCount = static_cast<uint32_t>(dag.nodes.size());
            reference.levelCount = dag.levelCount;
            reference.vertexRefCount = static_cast<uint32_t>(dag.vertexRefs.size());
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
            std::string_view cookKey, const AssetGuid& primitiveGuid,
            uint64_t vertexCount) {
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
            return decodeModelClusterDag(section->bytes, vertexCount);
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
                     reference.vertexRefCount, reference.localIndexCount,
                     reference.maxTriangles, reference.maxVertices }) {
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
                     &reference.vertexRefCount, &reference.localIndexCount,
                     &reference.maxTriangles, &reference.maxVertices }) {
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
        std::vector<std::byte> output;
        output.reserve(kDagHeaderSize + dag.clusters.size() * sizeof(ModelCluster) +
            dag.groups.size() * sizeof(ModelClusterGroup) +
            dag.nodes.size() * sizeof(ModelClusterNode) +
            dag.vertexRefs.size() * sizeof(uint32_t) + dag.localIndices.size());
        putText(output, std::string_view(kDagMagic.data(), kDagMagic.size()));
        put(output, kCookedModelClusterSchemaVersion);
        put(output, dag.levelCount);
        put(output, static_cast<uint32_t>(dag.clusters.size()));
        put(output, static_cast<uint32_t>(dag.groups.size()));
        put(output, static_cast<uint32_t>(dag.nodes.size()));
        put(output, static_cast<uint32_t>(dag.vertexRefs.size()));
        put(output, static_cast<uint32_t>(dag.localIndices.size()));
        putArray(output, dag.clusters);
        putArray(output, dag.groups);
        putArray(output, dag.nodes);
        putArray(output, dag.vertexRefs);
        putArray(output, dag.localIndices);
        return output;
    }

    bool isValidModelClusterDag(const ModelClusterDag& dag, uint64_t vertexCount) noexcept {
        if (dag.clusters.empty() || dag.groups.empty() || dag.levelCount == 0 ||
            dag.nodes.size() < dag.levelCount) {
            return false;
        }
        for (const ModelClusterGroup& group : dag.groups) {
            if (group.depth >= dag.levelCount || group.clusterCount == 0 ||
                group.firstCluster > dag.clusters.size() ||
                group.clusterCount > dag.clusters.size() - group.firstCluster) {
                return false;
            }
        }
        for (size_t index = 0; index < dag.clusters.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            if (cluster.group >= dag.groups.size() ||
                (cluster.refinedGroup != kNoModelClusterGroup &&
                    cluster.refinedGroup >= dag.groups.size()) ||
                cluster.triangleCount == 0 ||
                cluster.triangleCount > kModelClusterMaxTriangles ||
                cluster.vertexCount == 0 || cluster.vertexCount > kModelClusterMaxVertices ||
                cluster.firstVertexRef > dag.vertexRefs.size() ||
                cluster.vertexCount > dag.vertexRefs.size() - cluster.firstVertexRef ||
                cluster.firstLocalIndex > dag.localIndices.size() ||
                cluster.triangleCount * 3u > dag.localIndices.size() - cluster.firstLocalIndex) {
                return false;
            }
            const ModelClusterGroup& group = dag.groups[cluster.group];
            if (index < group.firstCluster || index >= group.firstCluster + group.clusterCount) {
                return false;
            }
            for (uint32_t item = 0; item < cluster.vertexCount; ++item) {
                if (dag.vertexRefs[cluster.firstVertexRef + item] >= vertexCount) return false;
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

    std::optional<ModelClusterDag> decodeModelClusterDag(std::span<const std::byte> bytes,
        uint64_t vertexCount) {
        Reader reader{ bytes };
        std::string magic;
        uint32_t schema = 0;
        uint32_t clusterCount = 0;
        uint32_t groupCount = 0;
        uint32_t nodeCount = 0;
        uint32_t vertexRefCount = 0;
        uint32_t localIndexCount = 0;
        ModelClusterDag dag;
        if (!reader.getText(magic, kDagMagic.size()) ||
            magic != std::string_view(kDagMagic.data(), kDagMagic.size()) ||
            !reader.get(schema) || schema != kCookedModelClusterSchemaVersion ||
            !reader.get(dag.levelCount) || !reader.get(clusterCount) ||
            !reader.get(groupCount) || !reader.get(nodeCount) ||
            !reader.get(vertexRefCount) || !reader.get(localIndexCount) ||
            !reader.getArray(dag.clusters, clusterCount) ||
            !reader.getArray(dag.groups, groupCount) ||
            !reader.getArray(dag.nodes, nodeCount) ||
            !reader.getArray(dag.vertexRefs, vertexRefCount) ||
            !reader.getArray(dag.localIndices, localIndexCount) ||
            reader.offset != bytes.size() || !isValidModelClusterDag(dag, vertexCount)) {
            return std::nullopt;
        }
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
            .cookerFeatureVersion = "model-clusters-v2",
        });
    }

    ModelClusterChildResult buildModelClusterChild(DerivedDataCache* cache,
        const CookTarget& target, const AssetGuid& primitiveGuid,
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelClusterBuildSettings& settings, std::stop_token stopToken) {
        ModelClusterChildResult result;
        const std::string cookKey = modelClusterCookKey(primitiveGuid, vertices,
            localTriangleIndices, settings, target);
        if (cache) {
            DdcReadResult cached = cache->read(cookKey);
            if (cached.status == DdcLookupStatus::Hit && cached.blob) {
                if (const std::optional<ModelClusterDag> dag = readChild(*cached.blob,
                        cookKey, primitiveGuid, vertices.size())) {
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
                    return result;
                }
            }
        }
        const ModelClusterDag dag =
            buildModelClusterDag(vertices, localTriangleIndices, settings, stopToken);
        if (dag.clusters.empty()) return result;
        if (!isValidModelClusterDag(dag, vertices.size())) {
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
        return result;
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
            primitive.primitiveGuid, primitive.vertexCount);
        if (!dag || dag->clusters.size() != reference.clusterCount ||
            dag->groups.size() != reference.groupCount ||
            dag->nodes.size() != reference.nodeCount ||
            dag->levelCount != reference.levelCount ||
            dag->vertexRefs.size() != reference.vertexRefCount ||
            dag->localIndices.size() != reference.localIndexCount) {
            addError(diagnostics, "MODEL_CLUSTER_CHILD_INVALID", field,
                "Cluster child does not match its parent reference.");
            return std::nullopt;
        }
        return dag;
    }

} // namespace Iridium
