#include "assets/model/ModelClusterRuntime.h"

#include "assets/model/ModelClusterProduct.h"
#include "renderer/rhi/GeometryClusters.h"

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace Iridium {

    namespace {

        void copySphere(float* destination, const ModelClusterBounds& bounds) {
            destination[0] = bounds.center[0];
            destination[1] = bounds.center[1];
            destination[2] = bounds.center[2];
            destination[3] = bounds.radius;
        }

        // Nodes on the longest root-to-leaf path (the traversal steps a
        // selection needs); the roots are nodes [0, levelCount).
        uint32_t hierarchyDepth(const ModelClusterDag& dag) {
            std::vector<uint32_t> depth(dag.nodes.size(), 0u);
            std::vector<uint32_t> stack;
            uint32_t deepest = 0;
            for (uint32_t root = 0; root < dag.levelCount && root < dag.nodes.size(); ++root) {
                depth[root] = 1u;
                stack.push_back(root);
            }
            while (!stack.empty()) {
                const uint32_t index = stack.back();
                stack.pop_back();
                deepest = (std::max)(deepest, depth[index]);
                const ModelClusterNode& node = dag.nodes[index];
                if (node.group != kNoModelClusterGroup) continue;
                for (uint32_t child = 0; child < node.childCount; ++child) {
                    const uint32_t childIndex = node.firstChild + child;
                    // A malformed hierarchy reports no depth (0: unknown).
                    if (childIndex >= dag.nodes.size() || depth[childIndex] != 0u) return 0u;
                    depth[childIndex] = depth[index] + 1u;
                    stack.push_back(childIndex);
                }
            }
            return deepest;
        }

    } // namespace

    namespace {

        uint64_t alignPage(uint64_t value) {
            return (value + GeometryClusterPageAlignment - 1u) &
                ~uint64_t{ GeometryClusterPageAlignment - 1u };
        }

        // Header, nodes, groups, each cluster's page and room for the page
        // table; returns the blob's offset in the stream and its header.
        uint64_t appendIndex(std::vector<std::byte>& stream, uint32_t levelCount,
            std::span<const ModelClusterGroup> groups,
            std::span<const ModelClusterNode> nodes,
            std::span<const ModelClusterPage> pages, uint32_t clusterCount,
            uint64_t pageBytes, GeometryClusterHeader& header) {
            header = {};
            header.clusterCount = clusterCount;
            header.nodeCount = static_cast<uint32_t>(nodes.size());
            header.levelCount = levelCount;
            uint64_t size = sizeof(GeometryClusterHeader);
            header.nodeOffset = static_cast<uint32_t>(size);
            size += nodes.size() * sizeof(GeometryClusterNode);
            header.groupOffset = static_cast<uint32_t>(size);
            size += groups.size() * sizeof(GeometryClusterGroup);
            header.clusterPageOffset = static_cast<uint32_t>(size);
            size += uint64_t{ clusterCount } * sizeof(uint32_t);
            header.pageTableOffset = static_cast<uint32_t>(size);
            size = alignPage(size + pages.size() * sizeof(GeometryClusterPageEntry));
            // Shaders address a primitive's cluster data with 32-bit offsets.
            if (size + pageBytes > std::numeric_limits<uint32_t>::max()) {
                throw std::length_error("Cluster data of one primitive exceeds 4 GiB.");
            }
            const uint64_t offset = stream.size();
            stream.resize(static_cast<size_t>(offset + size + pageBytes));
            std::byte* const base = stream.data() + offset;
            std::memcpy(base, &header, sizeof(header));
            for (size_t index = 0; index < nodes.size(); ++index) {
                const ModelClusterNode& source = nodes[index];
                GeometryClusterNode node;
                copySphere(node.sphere, source.bounds);
                node.error = source.bounds.error >= FLT_MAX
                    ? GeometryClusterRootError : source.bounds.error;
                node.group = source.group;
                node.firstChild = source.firstChild;
                node.childCount = source.childCount;
                node.cullSphere[0] = source.cullCenter[0];
                node.cullSphere[1] = source.cullCenter[1];
                node.cullSphere[2] = source.cullCenter[2];
                node.cullSphere[3] = source.cullRadius;
                std::memcpy(base + header.nodeOffset + index * sizeof(node), &node,
                    sizeof(node));
            }
            for (size_t index = 0; index < groups.size(); ++index) {
                const GeometryClusterGroup group{ groups[index].firstCluster,
                    groups[index].clusterCount };
                std::memcpy(base + header.groupOffset + index * sizeof(group), &group,
                    sizeof(group));
            }
            for (uint32_t pageIndex = 0; pageIndex < pages.size(); ++pageIndex) {
                const ModelClusterPage& page = pages[pageIndex];
                const GeometryClusterPageEntry entry{ 0u, page.firstCluster, 0u, 0u };
                std::memcpy(base + header.pageTableOffset + pageIndex * sizeof(entry),
                    &entry, sizeof(entry));
                for (uint32_t item = 0; item < page.clusterCount; ++item) {
                    std::memcpy(base + header.clusterPageOffset +
                        (page.firstCluster + item) * sizeof(uint32_t), &pageIndex,
                        sizeof(uint32_t));
                }
            }
            return offset;
        }

        // One page as the GPU holds it. `clusters`, `vertices` and
        // `localIndices` are the page's own (clusters keep the DAG's offsets).
        void writePage(std::byte* pageBase, std::span<const ModelClusterGroup> groups,
            std::span<const uint32_t> groupPages, const ModelClusterPage& page,
            const ModelCluster* clusters, const GeometryClusterVertex* vertices,
            const uint8_t* localIndices) {
            const uint32_t indexBase =
                page.clusterCount * static_cast<uint32_t>(sizeof(GeometryClusterRecord));
            const uint32_t vertexBase = indexBase + ((page.localIndexCount + 3u) & ~3u);
            for (uint32_t item = 0; item < page.clusterCount; ++item) {
                const ModelCluster& cluster = clusters[item];
                const ModelClusterGroup& group = groups[cluster.group];
                GeometryClusterRecord record;
                copySphere(record.boundsSphere, cluster.bounds);
                if (cluster.refinedGroup == kNoModelClusterGroup) {
                    copySphere(record.refinedSphere, cluster.bounds);
                    record.refinedError = 0.0f;
                } else {
                    const ModelClusterBounds& refined = groups[cluster.refinedGroup].simplified;
                    copySphere(record.refinedSphere, refined);
                    record.refinedError = refined.error;
                    record.refinedPage = groupPages[cluster.refinedGroup];
                }
                copySphere(record.parentSphere, group.simplified);
                record.parentError = group.simplified.error >= FLT_MAX
                    ? GeometryClusterRootError : group.simplified.error;
                record.coneAxisCutoff[0] = cluster.coneAxis[0];
                record.coneAxisCutoff[1] = cluster.coneAxis[1];
                record.coneAxisCutoff[2] = cluster.coneAxis[2];
                record.coneAxisCutoff[3] = cluster.coneCutoff;
                record.vertexWord = (vertexBase + (cluster.firstVertex - page.firstVertex) *
                    static_cast<uint32_t>(sizeof(GeometryClusterVertex))) / 4u;
                record.localIndexByte = indexBase +
                    (cluster.firstLocalIndex - page.firstLocalIndex);
                record.counts = cluster.triangleCount | (cluster.vertexCount << 8u);
                record.level = group.depth;
                std::memcpy(pageBase + item * sizeof(record), &record, sizeof(record));
            }
            std::memcpy(pageBase + indexBase, localIndices, page.localIndexCount);
            std::memcpy(pageBase + vertexBase, vertices,
                size_t{ page.vertexCount } * sizeof(GeometryClusterVertex));
        }

    } // namespace

    std::vector<uint32_t> modelClusterGroupPages(std::span<const ModelClusterPage> pages,
        size_t groupCount) {
        std::vector<uint32_t> groupPages(groupCount, 0u);
        for (uint32_t index = 0; index < pages.size(); ++index) {
            for (uint32_t item = 0; item < pages[index].groupCount; ++item)
                groupPages[pages[index].firstGroup + item] = index;
        }
        return groupPages;
    }

    uint64_t appendGeometryClusterBlob(std::vector<std::byte>& stream,
        const ModelClusterDag& dag, uint32_t residentPages) {
        residentPages = (std::max)(residentPages, 1u);
        // Resident pages are packed one after another after the index;
        // offset 0 marks an absent page.
        uint64_t pageBytes = 0;
        for (size_t index = 0; index < dag.pages.size() && index < residentPages; ++index) {
            const ModelClusterPage& page = dag.pages[index];
            pageBytes += alignPage(modelClusterPageGpuBytes(page.clusterCount,
                page.localIndexCount, page.vertexCount));
        }
        GeometryClusterHeader header;
        const uint64_t offset = appendIndex(stream, dag.levelCount, dag.groups, dag.nodes,
            dag.pages, static_cast<uint32_t>(dag.clusters.size()), pageBytes, header);
        std::byte* const base = stream.data() + offset;
        const std::vector<uint32_t> groupPages =
            modelClusterGroupPages(dag.pages, dag.groups.size());
        uint64_t pageOffset = alignPage(header.pageTableOffset +
            dag.pages.size() * sizeof(GeometryClusterPageEntry));
        for (uint32_t pageIndex = 0; pageIndex < dag.pages.size() &&
                pageIndex < residentPages; ++pageIndex) {
            const ModelClusterPage& page = dag.pages[pageIndex];
            const GeometryClusterPageEntry entry{
                static_cast<uint32_t>(pageOffset / GeometryClusterPageAlignment),
                page.firstCluster, 0u, 0u };
            std::memcpy(base + header.pageTableOffset + pageIndex * sizeof(entry), &entry,
                sizeof(entry));
            writePage(base + pageOffset, dag.groups, groupPages, page,
                dag.clusters.data() + page.firstCluster,
                dag.vertices.data() + page.firstVertex,
                dag.localIndices.data() + page.firstLocalIndex);
            pageOffset += alignPage(modelClusterPageGpuBytes(page.clusterCount,
                page.localIndexCount, page.vertexCount));
        }
        return offset;
    }

    uint64_t appendGeometryClusterIndexBlob(std::vector<std::byte>& stream,
        const ModelClusterIndex& index, uint32_t& pageTableOffset) {
        GeometryClusterHeader header;
        const uint64_t offset = appendIndex(stream, index.levelCount, index.groups,
            index.nodes, index.pages, index.clusterCount, 0u, header);
        pageTableOffset = header.pageTableOffset;
        return offset;
    }

    void buildGeometryClusterPage(const ModelClusterStreamSource& source, uint32_t page,
        const ModelClusterPageData& data, std::vector<std::byte>& bytes) {
        const ModelClusterPage& layout = source.index.pages[page];
        bytes.assign(static_cast<size_t>(alignPage(modelClusterPageGpuBytes(
            layout.clusterCount, layout.localIndexCount, layout.vertexCount))), std::byte{});
        writePage(bytes.data(), source.index.groups, source.groupPages, layout,
            data.clusters.data(), data.vertices.data(), data.localIndices.data());
    }

    std::shared_ptr<const CookedModelClusterRuntime> loadModelClusterRuntime(
        const CookedModelProductData& data, const CookedArtifactResolver* resolver,
        bool streamPages) {
        if (data.clusterReferences.empty() || resolver == nullptr) return nullptr;
        auto runtime = std::make_shared<CookedModelClusterRuntime>();
        if (!streamPages) {
            uint64_t reserve = 0;
            for (const CookedModelClusterReference& reference : data.clusterReferences) {
                reserve += sizeof(GeometryClusterHeader) + 16u +
                    uint64_t{ reference.nodeCount } * sizeof(GeometryClusterNode) +
                    uint64_t{ reference.groupCount } * sizeof(GeometryClusterGroup) +
                    uint64_t{ reference.clusterCount } *
                        (sizeof(GeometryClusterRecord) + sizeof(uint32_t)) +
                    uint64_t{ reference.pageCount } *
                        (sizeof(GeometryClusterPageEntry) + 20u) +
                    uint64_t{ reference.vertexCount } * sizeof(GeometryClusterVertex) +
                    reference.localIndexCount;
            }
            runtime->blob.reserve(static_cast<size_t>(reserve));
        }
        size_t unavailable = 0;
        for (const CookedModelClusterReference& reference : data.clusterReferences) {
            std::vector<CookDiagnostic> diagnostics;
            const CookedModelPrimitive& primitive =
                data.manifest.primitives[reference.primitiveIndex];
            if (streamPages) {
                // Only the index is resident; the streamer brings the pages.
                std::optional<std::vector<std::byte>> section = resolveModelClusterSection(
                    reference, primitive, resolver, diagnostics);
                std::optional<ModelClusterIndex> index =
                    section ? readModelClusterIndex(*section) : std::nullopt;
                if (!index || index->clusterCount != reference.clusterCount ||
                    index->pages.size() != reference.pageCount) {
                    ++unavailable;
                    continue;
                }
                auto source = std::make_shared<ModelClusterStreamSource>();
                source->section = std::move(*section);
                source->groupPages =
                    modelClusterGroupPages(index->pages, index->groups.size());
                source->index = std::move(*index);
                ModelClusterDag hierarchy;
                hierarchy.levelCount = source->index.levelCount;
                hierarchy.nodes = source->index.nodes;
                uint32_t pageTableOffset = 0;
                const uint64_t offset = appendGeometryClusterIndexBlob(runtime->blob,
                    source->index, pageTableOffset);
                runtime->ranges.push_back({ reference.primitiveIndex, offset,
                    source->index.clusterCount, hierarchyDepth(hierarchy),
                    pageTableOffset, std::move(source) });
                continue;
            }
            const std::optional<ModelClusterDag> dag = resolveModelClusterDag(reference,
                primitive, resolver, diagnostics);
            if (!dag) {
                ++unavailable;
                continue;
            }
            const uint64_t offset = appendGeometryClusterBlob(runtime->blob, *dag);
            runtime->ranges.push_back({ reference.primitiveIndex, offset,
                static_cast<uint32_t>(dag->clusters.size()), hierarchyDepth(*dag) });
            GeometryClusterHeader header;
            std::memcpy(&header, runtime->blob.data() + offset, sizeof(header));
            runtime->ranges.back().pageTableOffset = header.pageTableOffset;
        }
        // M8b.1: a child that is missing or was cooked for another cluster
        // format leaves its primitive on the indexed path; say so.
        if (unavailable != 0) {
            std::cerr << "Cluster data of " << unavailable << " of "
                << data.clusterReferences.size() << " primitives is missing or was cooked "
                "for another cluster format (expected schema "
                << kCookedModelClusterSchemaVersion << "); they draw through the indexed "
                "path until the model is cooked again." << std::endl;
        }
        if (runtime->ranges.empty()) return nullptr;
        return runtime;
    }

} // namespace Iridium
