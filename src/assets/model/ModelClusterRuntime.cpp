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
        const ModelClusterDag& dag) {
        const uint64_t recordBytes = dag.clusters.size() * sizeof(GeometryClusterRecord);
        const uint64_t vertexRefBytes = dag.vertexRefs.size() * sizeof(uint32_t);
        const uint64_t localIndexBytes = (dag.localIndices.size() + 3u) & ~uint64_t{ 3 };
        const uint64_t nodeBytes = dag.nodes.size() * sizeof(GeometryClusterNode);
        const uint64_t groupBytes = dag.groups.size() * sizeof(GeometryClusterGroup);
        const uint64_t size = (sizeof(GeometryClusterHeader) + recordBytes +
            vertexRefBytes + localIndexBytes + nodeBytes + groupBytes + 15u) & ~uint64_t{ 15 };
        if (size > std::numeric_limits<uint32_t>::max()) {
            throw std::length_error("Cluster data of one primitive exceeds 4 GiB.");
        }
        const uint64_t offset = stream.size();
        stream.resize(static_cast<size_t>(offset + size));
        std::byte* const base = stream.data() + offset;

        GeometryClusterHeader header;
        header.clusterCount = static_cast<uint32_t>(dag.clusters.size());
        header.vertexRefOffset =
            static_cast<uint32_t>(sizeof(GeometryClusterHeader) + recordBytes);
        header.localIndexOffset = static_cast<uint32_t>(header.vertexRefOffset + vertexRefBytes);
        header.nodeOffset = static_cast<uint32_t>(header.localIndexOffset + localIndexBytes);
        header.nodeCount = static_cast<uint32_t>(dag.nodes.size());
        header.levelCount = dag.levelCount;
        header.groupOffset = static_cast<uint32_t>(header.nodeOffset + nodeBytes);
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

        for (size_t index = 0; index < dag.clusters.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            const ModelClusterGroup& group = dag.groups[cluster.group];
            GeometryClusterRecord record;
            copySphere(record.boundsSphere, cluster.bounds);
            if (cluster.refinedGroup == kNoModelClusterGroup) {
                copySphere(record.refinedSphere, cluster.bounds);
                record.refinedError = 0.0f;
            } else {
                const ModelClusterBounds& refined = dag.groups[cluster.refinedGroup].simplified;
                copySphere(record.refinedSphere, refined);
                record.refinedError = refined.error;
            }
            copySphere(record.parentSphere, group.simplified);
            record.parentError = group.simplified.error >= FLT_MAX
                ? GeometryClusterRootError : group.simplified.error;
            record.coneAxisCutoff[0] = cluster.coneAxis[0];
            record.coneAxisCutoff[1] = cluster.coneAxis[1];
            record.coneAxisCutoff[2] = cluster.coneAxis[2];
            record.coneAxisCutoff[3] = cluster.coneCutoff;
            record.vertexRefStart = cluster.firstVertexRef;
            record.localIndexStart = cluster.firstLocalIndex;
            record.counts = cluster.triangleCount | (cluster.vertexCount << 8u);
            record.level = group.depth;
            std::memcpy(base + sizeof(header) + index * sizeof(record), &record, sizeof(record));
        }
        if (!dag.vertexRefs.empty()) {
            std::memcpy(base + header.vertexRefOffset, dag.vertexRefs.data(),
                static_cast<size_t>(vertexRefBytes));
        }
        if (!dag.localIndices.empty()) {
            std::memcpy(base + header.localIndexOffset, dag.localIndices.data(),
                dag.localIndices.size());
        }
        return offset;
    }

    std::shared_ptr<const CookedModelClusterRuntime> loadModelClusterRuntime(
        const CookedModelProductData& data, const CookedArtifactResolver* resolver) {
        if (data.clusterReferences.empty() || resolver == nullptr) return nullptr;
        auto runtime = std::make_shared<CookedModelClusterRuntime>();
        uint64_t reserve = 0;
        for (const CookedModelClusterReference& reference : data.clusterReferences) {
            reserve += sizeof(GeometryClusterHeader) + 16u +
                uint64_t{ reference.nodeCount } * sizeof(GeometryClusterNode) +
                uint64_t{ reference.groupCount } * sizeof(GeometryClusterGroup) +
                uint64_t{ reference.clusterCount } * sizeof(GeometryClusterRecord) +
                uint64_t{ reference.vertexRefCount } * sizeof(uint32_t) +
                reference.localIndexCount + 4u;
        }
        runtime->blob.reserve(static_cast<size_t>(reserve));
        size_t unavailable = 0;
        for (const CookedModelClusterReference& reference : data.clusterReferences) {
            std::vector<CookDiagnostic> diagnostics;
            const std::optional<ModelClusterDag> dag = resolveModelClusterDag(reference,
                data.manifest.primitives[reference.primitiveIndex], resolver, diagnostics);
            if (!dag) {
                ++unavailable;
                continue;
            }
            const uint64_t offset = appendGeometryClusterBlob(runtime->blob, *dag);
            runtime->ranges.push_back({ reference.primitiveIndex, offset,
                static_cast<uint32_t>(dag->clusters.size()), hierarchyDepth(*dag) });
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
