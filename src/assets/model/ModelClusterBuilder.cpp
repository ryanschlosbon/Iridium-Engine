#include "assets/model/ModelClusterBuilder.h"

#include <meshoptimizer.h>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define CLUSTERLOD_IMPLEMENTATION
#include <clusterlod.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace Iridium {

    namespace {

        // Normal (three weighted components) then texCoord0 (two components,
        // unweighted, protected so UV seams survive permissive simplification).
        // CookedModelVertex stores them back to back.
        static_assert(offsetof(CookedModelVertex, texCoord0) ==
            offsetof(CookedModelVertex, normal) + 3 * sizeof(float));
        static_assert(sizeof(CookedModelVertex) % sizeof(float) == 0);
        constexpr float kAttributeWeights[3] = { 0.5f, 0.5f, 0.5f };
        constexpr unsigned int kAttributeProtectMask = (1u << 3) | (1u << 4);

        struct BuildStopped {};

        ModelClusterBounds toBounds(const clodBounds& source) {
            return { { source.center[0], source.center[1], source.center[2] },
                source.radius, source.error };
        }

    } // namespace

    ModelClusterDag buildModelClusterDag(
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelClusterBuildSettings& settings,
        std::stop_token stopToken) {
        if (settings.maxTriangles < 4 ||
            settings.maxTriangles > kModelClusterMaxTriangles ||
            settings.maxVertices < 4 ||
            settings.maxVertices > kModelClusterMaxVertices ||
            settings.hierarchyWidth < 2 || settings.hierarchyWidth > 32 ||
            !(settings.sloppyErrorFactor >= 1.0f && settings.sloppyErrorFactor <= 1024.0f)) {
            throw std::invalid_argument("Cluster build settings are out of range.");
        }
        if (localTriangleIndices.size() % 3u != 0u) {
            throw std::invalid_argument("Cluster build needs whole triangles.");
        }
        if (vertices.size() > std::numeric_limits<uint32_t>::max()) {
            throw std::invalid_argument("Cluster build has too many vertices.");
        }
        for (const uint32_t index : localTriangleIndices) {
            if (index >= vertices.size()) {
                throw std::invalid_argument("Cluster build index is out of range.");
            }
        }
        ModelClusterDag dag;
        if (localTriangleIndices.empty()) return dag;

        clodConfig config = clodDefaultConfig(settings.maxTriangles);
        config.max_vertices = settings.maxVertices;
        config.optimize_bounds = true;
        config.simplify_fallback_sloppy = settings.sloppyFallback != 0u;
        config.simplify_error_factor_sloppy = settings.sloppyErrorFactor;
        config.simplify_preserve_folds = settings.preserveFolds != 0u;
        config.simplify_permissive = settings.permissive != 0u;

        clodMesh mesh{};
        mesh.indices = localTriangleIndices.data();
        mesh.index_count = localTriangleIndices.size();
        mesh.vertex_count = vertices.size();
        mesh.vertex_positions = vertices.front().position.data();
        mesh.vertex_positions_stride = sizeof(CookedModelVertex);
        mesh.vertex_attributes = vertices.front().normal.data();
        mesh.vertex_attributes_stride = sizeof(CookedModelVertex);
        mesh.attribute_weights = kAttributeWeights;
        mesh.attribute_count = std::size(kAttributeWeights);
        mesh.attribute_protect_mask = kAttributeProtectMask;

        // The surface's orientation at each vertex: the area-weighted sum of
        // the original triangles' geometric normals around it. Simplified
        // levels only use original vertices, so every corner has one.
        std::vector<std::array<double, 3>> windingNormals;
        const auto triangleNormal = [&](uint32_t a, uint32_t b, uint32_t c) {
            const std::array<float, 3>& p0 = vertices[a].position;
            const std::array<float, 3>& p1 = vertices[b].position;
            const std::array<float, 3>& p2 = vertices[c].position;
            const double e0[3]{ double(p1[0]) - p0[0], double(p1[1]) - p0[1],
                double(p1[2]) - p0[2] };
            const double e1[3]{ double(p2[0]) - p0[0], double(p2[1]) - p0[1],
                double(p2[2]) - p0[2] };
            return std::array<double, 3>{ e0[1] * e1[2] - e0[2] * e1[1],
                e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0] };
        };
        if (settings.orientToSource != 0u) {
            windingNormals.assign(vertices.size(), {});
            for (size_t corner = 0; corner + 2u < localTriangleIndices.size(); corner += 3u) {
                const std::array<double, 3> normal = triangleNormal(
                    localTriangleIndices[corner], localTriangleIndices[corner + 1u],
                    localTriangleIndices[corner + 2u]);
                for (size_t item = 0; item < 3u; ++item) {
                    std::array<double, 3>& sum =
                        windingNormals[localTriangleIndices[corner + item]];
                    sum[0] += normal[0];
                    sum[1] += normal[1];
                    sum[2] += normal[2];
                }
            }
        }
        // True when the triangle clearly faces against the surface at all
        // three corners (a corner whose orientation cancels out never counts).
        const auto facesAgainstSource = [&](uint32_t a, uint32_t b, uint32_t c) {
            const std::array<double, 3> normal = triangleNormal(a, b, c);
            const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] +
                normal[2] * normal[2]);
            if (!(length > 0.0)) return false;
            for (const uint32_t corner : { a, b, c }) {
                const std::array<double, 3>& winding = windingNormals[corner];
                const double windingLength = std::sqrt(winding[0] * winding[0] +
                    winding[1] * winding[1] + winding[2] * winding[2]);
                const double facing = normal[0] * winding[0] + normal[1] * winding[1] +
                    normal[2] * winding[2];
                if (!(facing < -0.1 * length * windingLength)) return false;
            }
            return true;
        };

        std::vector<clodGroup> sourceGroups;
        uint32_t levelCount = 0;
        unsigned int clusterVertices[256];
        unsigned char clusterTriangles[kModelClusterMaxTriangles * 3u];

        const auto output = [&](clodGroup group, const clodCluster* clusters,
            size_t clusterCount) -> int {
            if (stopToken.stop_requested()) throw BuildStopped{};
            const uint32_t groupIndex = static_cast<uint32_t>(dag.groups.size());
            dag.groups.push_back({ static_cast<uint32_t>(group.depth),
                static_cast<uint32_t>(dag.clusters.size()),
                static_cast<uint32_t>(clusterCount), toBounds(group.simplified) });
            sourceGroups.push_back(group);
            levelCount = std::max(levelCount, static_cast<uint32_t>(group.depth) + 1u);
            for (size_t item = 0; item < clusterCount; ++item) {
                const clodCluster& source = clusters[item];
                if (source.index_count > std::size(clusterTriangles) ||
                    source.vertex_count > settings.maxVertices) {
                    throw std::runtime_error("Cluster builder exceeded its limits.");
                }
                const size_t vertexCount = clodLocalIndices(clusterVertices,
                    clusterTriangles, source.indices, source.index_count);
                if (settings.orientToSource != 0u && group.depth > 0) {
                    for (size_t corner = 0; corner + 2u < source.index_count; corner += 3u) {
                        if (facesAgainstSource(clusterVertices[clusterTriangles[corner]],
                                clusterVertices[clusterTriangles[corner + 1u]],
                                clusterVertices[clusterTriangles[corner + 2u]])) {
                            std::swap(clusterTriangles[corner + 1u],
                                clusterTriangles[corner + 2u]);
                        }
                    }
                }
                const meshopt_Bounds cone = meshopt_computeMeshletBounds(
                    clusterVertices, clusterTriangles, source.index_count / 3u,
                    mesh.vertex_positions, mesh.vertex_count,
                    mesh.vertex_positions_stride);
                ModelCluster cluster;
                cluster.group = groupIndex;
                cluster.refinedGroup = source.refined < 0
                    ? kNoModelClusterGroup : static_cast<uint32_t>(source.refined);
                cluster.firstVertexRef = static_cast<uint32_t>(dag.vertexRefs.size());
                cluster.vertexCount = static_cast<uint32_t>(vertexCount);
                cluster.firstLocalIndex = static_cast<uint32_t>(dag.localIndices.size());
                cluster.triangleCount = static_cast<uint32_t>(source.index_count / 3u);
                cluster.bounds = toBounds(source.bounds);
                cluster.bounds.error = 0.0f;
                cluster.coneAxis = { cone.cone_axis[0], cone.cone_axis[1],
                    cone.cone_axis[2] };
                cluster.coneCutoff = cone.cone_cutoff;
                dag.vertexRefs.insert(dag.vertexRefs.end(), clusterVertices,
                    clusterVertices + vertexCount);
                dag.localIndices.insert(dag.localIndices.end(), clusterTriangles,
                    clusterTriangles + source.index_count);
                dag.clusters.push_back(cluster);
            }
            if (dag.vertexRefs.size() > std::numeric_limits<uint32_t>::max() ||
                dag.localIndices.size() > std::numeric_limits<uint32_t>::max()) {
                throw std::runtime_error("Cluster DAG exceeds 32-bit offsets.");
            }
            return static_cast<int>(groupIndex);
        };
        try {
            clodBuild(config, mesh, output);
        } catch (const BuildStopped&) {
            return {};
        }

        std::vector<clodNode> nodes(clodBuildHierarchyBound(sourceGroups.size(),
            settings.hierarchyWidth, levelCount));
        nodes.resize(clodBuildHierarchy(nodes.data(), sourceGroups.data(),
            sourceGroups.size(), settings.hierarchyWidth, levelCount));
        dag.nodes.reserve(nodes.size());
        for (const clodNode& node : nodes) {
            dag.nodes.push_back({ toBounds(node.bounds),
                node.group < 0 ? kNoModelClusterGroup
                               : static_cast<uint32_t>(node.group),
                node.child_offset, node.child_count });
        }
        // Culling spheres, children before parents: a leaf's sphere encloses
        // its group's cluster spheres, an internal node's its children's.
        struct Sphere { float center[3]; float radius; };
        std::vector<Sphere> spheres;
        std::vector<uint8_t> done(dag.nodes.size(), 0u);
        const auto enclose = [&](ModelClusterNode& node) {
            const meshopt_Bounds bounds = meshopt_computeSphereBounds(spheres.front().center,
                spheres.size(), sizeof(Sphere), &spheres.front().radius, sizeof(Sphere));
            node.cullCenter = { bounds.center[0], bounds.center[1], bounds.center[2] };
            node.cullRadius = bounds.radius;
        };
        std::vector<uint32_t> stack;
        for (uint32_t root = 0; root < dag.nodes.size(); ++root) {
            if (done[root] != 0u) continue;
            stack.push_back(root);
            while (!stack.empty()) {
                const uint32_t index = stack.back();
                ModelClusterNode& node = dag.nodes[index];
                if (node.group != kNoModelClusterGroup) {
                    const ModelClusterGroup& group = dag.groups[node.group];
                    spheres.clear();
                    for (uint32_t item = 0; item < group.clusterCount; ++item) {
                        const ModelClusterBounds& bounds =
                            dag.clusters[group.firstCluster + item].bounds;
                        spheres.push_back({ { bounds.center[0], bounds.center[1],
                            bounds.center[2] }, bounds.radius });
                    }
                    enclose(node);
                    done[index] = 1u;
                    stack.pop_back();
                    continue;
                }
                bool waiting = false;
                for (uint32_t child = 0; child < node.childCount; ++child) {
                    if (done[node.firstChild + child] == 0u) {
                        stack.push_back(node.firstChild + child);
                        waiting = true;
                    }
                }
                if (waiting) continue;
                spheres.clear();
                for (uint32_t child = 0; child < node.childCount; ++child) {
                    const ModelClusterNode& source = dag.nodes[node.firstChild + child];
                    spheres.push_back({ { source.cullCenter[0], source.cullCenter[1],
                        source.cullCenter[2] }, source.cullRadius });
                }
                if (!spheres.empty()) enclose(node);
                done[index] = 1u;
                stack.pop_back();
            }
        }
        dag.levelCount = levelCount;
        return dag;
    }

} // namespace Iridium
