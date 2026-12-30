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

    uint64_t appendGeometryClusterBlob(std::vector<std::byte>& stream,
        const ModelClusterDag& dag, uint32_t residentPages) {
        residentPages = (std::max)(residentPages, 1u);
        const auto align = [](uint64_t value) {
            return (value + GeometryClusterPageAlignment - 1u) &
                ~uint64_t{ GeometryClusterPageAlignment - 1u };
        };
        GeometryClusterHeader header;
        header.clusterCount = static_cast<uint32_t>(dag.clusters.size());
        header.nodeCount = static_cast<uint32_t>(dag.nodes.size());
        header.levelCount = dag.levelCount;
        uint64_t size = sizeof(GeometryClusterHeader);
        header.nodeOffset = static_cast<uint32_t>(size);
        size += dag.nodes.size() * sizeof(GeometryClusterNode);
        header.groupOffset = static_cast<uint32_t>(size);
        size += dag.groups.size() * sizeof(GeometryClusterGroup);
        header.clusterPageOffset = static_cast<uint32_t>(size);
        size += dag.clusters.size() * sizeof(uint32_t);
        header.pageTableOffset = static_cast<uint32_t>(size);
        size = align(size + dag.pages.size() * sizeof(GeometryClusterPageEntry));
        // Resident pages are packed one after another; offset 0 marks an
        // absent page.
        std::vector<uint64_t> pageOffsets(dag.pages.size(), 0u);
        for (size_t index = 0; index < dag.pages.size() && index < residentPages; ++index) {
            const ModelClusterPage& page = dag.pages[index];
            pageOffsets[index] = size;
            size = align(size + modelClusterPageGpuBytes(page.clusterCount,
                page.localIndexCount, page.vertexCount));
        }
        // Shaders address a primitive's cluster data with 32-bit byte offsets.
        if (size > std::numeric_limits<uint32_t>::max()) {
            throw std::length_error("Cluster data of one primitive exceeds 4 GiB.");
        }
        const uint64_t offset = stream.size();
        stream.resize(static_cast<size_t>(offset + size));
        std::byte* const base = stream.data() + offset;

        std::memcpy(base, &header, sizeof(header));
        for (size_t index = 0; index < dag.nodes.size(); ++index) {
            const ModelClusterNode& source = dag.nodes[index];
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
            std::memcpy(base + header.nodeOffset + index * sizeof(node), &node, sizeof(node));
        }
        for (size_t index = 0; index < dag.groups.size(); ++index) {
            const GeometryClusterGroup group{ dag.groups[index].firstCluster,
                dag.groups[index].clusterCount };
            std::memcpy(base + header.groupOffset + index * sizeof(group), &group,
                sizeof(group));
        }
        std::vector<uint32_t> groupPages(dag.groups.size());
        for (uint32_t index = 0; index < dag.pages.size(); ++index) {
            const ModelClusterPage& page = dag.pages[index];
            for (uint32_t item = 0; item < page.groupCount; ++item)
                groupPages[page.firstGroup + item] = index;
        }

        for (uint32_t pageIndex = 0; pageIndex < dag.pages.size(); ++pageIndex) {
            const ModelClusterPage& page = dag.pages[pageIndex];
            const GeometryClusterPageEntry entry{
                static_cast<uint32_t>(pageOffsets[pageIndex] / GeometryClusterPageAlignment),
                page.firstCluster };
            std::memcpy(base + header.pageTableOffset + pageIndex * sizeof(entry), &entry,
                sizeof(entry));
            for (uint32_t item = 0; item < page.clusterCount; ++item) {
                std::memcpy(base + header.clusterPageOffset +
                    (page.firstCluster + item) * sizeof(uint32_t), &pageIndex,
                    sizeof(uint32_t));
            }
            if (pageOffsets[pageIndex] == 0u) continue;
            std::byte* const pageBase = base + pageOffsets[pageIndex];
            const uint32_t indexBase =
                page.clusterCount * static_cast<uint32_t>(sizeof(GeometryClusterRecord));
            const uint32_t vertexBase = indexBase + ((page.localIndexCount + 3u) & ~3u);
            for (uint32_t item = 0; item < page.clusterCount; ++item) {
                const uint32_t index = page.firstCluster + item;
                const ModelCluster& cluster = dag.clusters[index];
                const ModelClusterGroup& group = dag.groups[cluster.group];
                GeometryClusterRecord record;
                copySphere(record.boundsSphere, cluster.bounds);
                if (cluster.refinedGroup == kNoModelClusterGroup) {
                    copySphere(record.refinedSphere, cluster.bounds);
                    record.refinedError = 0.0f;
                } else {
                    const ModelClusterBounds& refined =
                        dag.groups[cluster.refinedGroup].simplified;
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
            std::memcpy(pageBase + indexBase, dag.localIndices.data() + page.firstLocalIndex,
                page.localIndexCount);
            std::memcpy(pageBase + vertexBase, dag.vertices.data() + page.firstVertex,
                size_t{ page.vertexCount } * sizeof(GeometryClusterVertex));
        }
        return offset;
    }

    std::shared_ptr<const CookedModelClusterRuntime> loadModelClusterRuntime(
        const CookedModelProductData& data, const CookedArtifactResolver* resolver,
        uint64_t pageBudgetBytes) {
        if (data.clusterReferences.empty() || resolver == nullptr) return nullptr;
        auto runtime = std::make_shared<CookedModelClusterRuntime>();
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
        runtime->blob.reserve(static_cast<size_t>(
            pageBudgetBytes != 0 ? (std::min)(reserve, pageBudgetBytes * 2u) : reserve));
        uint64_t modelPageBytes = 0;
        for (const CookedModelClusterReference& reference : data.clusterReferences) {
            modelPageBytes += modelClusterPageGpuBytes(reference.clusterCount,
                reference.localIndexCount, reference.vertexCount);
        }
        size_t unavailable = 0;
        for (const CookedModelClusterReference& reference : data.clusterReferences) {
            std::vector<CookDiagnostic> diagnostics;
            const std::optional<ModelClusterDag> dag = resolveModelClusterDag(reference,
                data.manifest.primitives[reference.primitiveIndex], resolver, diagnostics);
            if (!dag) {
                ++unavailable;
                continue;
            }
            // The primitive's share of the budget, as a prefix of its pages.
            uint32_t residentPages = 0xffffffffu;
            if (pageBudgetBytes != 0 && modelPageBytes > pageBudgetBytes) {
                const double share = static_cast<double>(pageBudgetBytes) *
                    static_cast<double>(modelClusterPageGpuBytes(reference.clusterCount,
                        reference.localIndexCount, reference.vertexCount)) /
                    static_cast<double>(modelPageBytes);
                uint64_t bytes = 0;
                residentPages = 0;
                for (const ModelClusterPage& page : dag->pages) {
                    bytes += modelClusterPageGpuBytes(page.clusterCount,
                        page.localIndexCount, page.vertexCount);
                    if (residentPages != 0 && static_cast<double>(bytes) > share) break;
                    ++residentPages;
                }
            }
            const uint64_t offset =
                appendGeometryClusterBlob(runtime->blob, *dag, residentPages);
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
