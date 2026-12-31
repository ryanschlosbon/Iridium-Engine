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
#include <cfloat>
#include <cstring>
#include <unordered_map>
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

        // A cluster's own copy of a vertex. `refit` is set for a level whose
        // simplification may have changed the normal: the tangent is then
        // made perpendicular to it again.
        GeometryClusterVertex packVertex(const CookedModelVertex& vertex, bool refit) {
            std::array<float, 4> tangent = vertex.tangent;
            if (refit) {
                const std::array<float, 3>& n = vertex.normal;
                const float nn = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
                if (nn > 0.0f) {
                    const float along = (tangent[0] * n[0] + tangent[1] * n[1] +
                        tangent[2] * n[2]) / nn;
                    const std::array<float, 3> across{ tangent[0] - along * n[0],
                        tangent[1] - along * n[1], tangent[2] - along * n[2] };
                    if (across[0] * across[0] + across[1] * across[1] +
                            across[2] * across[2] > 1.0e-12f) {
                        tangent = { across[0], across[1], across[2], tangent[3] };
                    }
                }
            }
            return packGeometryClusterVertex(vertex.position.data(), vertex.color.data(),
                vertex.normal.data(), vertex.texCoord0.data(), tangent.data(),
                vertex.texCoord1.data());
        }

        // A cluster is in the uniform cut for thresholds in [low, its group's
        // error): low is the error of the finer group it was simplified from.
        float cutLow(const ModelClusterDag& dag, const ModelCluster& cluster) {
            return cluster.refinedGroup == kNoModelClusterGroup
                ? 0.0f : dag.groups[cluster.refinedGroup].simplified.error;
        }

        // The cut's triangle count after each threshold, thresholds ascending.
        struct CutStep { float threshold; uint64_t triangles; };
        std::vector<CutStep> cutSteps(const ModelClusterDag& dag) {
            struct Event { float threshold; int64_t triangles; };
            std::vector<Event> events;
            events.reserve(dag.clusters.size() * 2u + 1u);
            events.push_back({ 0.0f, 0 });
            for (const ModelCluster& cluster : dag.clusters) {
                events.push_back({ cutLow(dag, cluster), int64_t{ cluster.triangleCount } });
                const float high = dag.groups[cluster.group].simplified.error;
                if (high < FLT_MAX) events.push_back({ high, -int64_t{ cluster.triangleCount } });
            }
            std::ranges::stable_sort(events, {}, &Event::threshold);
            std::vector<CutStep> steps;
            int64_t triangles = 0;
            for (size_t index = 0; index < events.size();) {
                const float value = events[index].threshold;
                for (; index < events.size() && events[index].threshold == value; ++index)
                    triangles += events[index].triangles;
                steps.push_back({ value, static_cast<uint64_t>(triangles) });
            }
            return steps;
        }

        // The cut at `threshold` as an indexed mesh, welded.
        void cutMesh(const ModelClusterDag& dag, float threshold,
            std::vector<CookedModelVertex>& vertices, std::vector<uint32_t>& indices) {
            struct Hash {
                size_t operator()(const GeometryClusterVertex& vertex) const noexcept {
                    uint32_t words[GeometryClusterVertexWords];
                    std::memcpy(words, &vertex, sizeof(words));
                    uint64_t hash = 0xcbf29ce484222325ull;
                    for (const uint32_t word : words) hash = (hash ^ word) * 0x100000001b3ull;
                    return static_cast<size_t>(hash);
                }
            };
            std::unordered_map<GeometryClusterVertex, uint32_t, Hash> welded;
            for (const ModelCluster& cluster : dag.clusters) {
                if (!(cutLow(dag, cluster) <= threshold &&
                        dag.groups[cluster.group].simplified.error > threshold)) {
                    continue;
                }
                for (uint32_t corner = 0; corner < cluster.triangleCount * 3u; ++corner) {
                    const GeometryClusterVertex& vertex = dag.vertices[cluster.firstVertex +
                        dag.localIndices[cluster.firstLocalIndex + corner]];
                    const auto [found, added] = welded.try_emplace(vertex,
                        static_cast<uint32_t>(vertices.size()));
                    if (added) {
                        CookedModelVertex output;
                        std::memcpy(output.position.data(), vertex.position, 12);
                        std::memcpy(output.texCoord0.data(), vertex.texCoord0, 8);
                        std::memcpy(output.texCoord1.data(), vertex.texCoord1, 8);
                        unpackGeometryClusterVertex(vertex, output.color.data(),
                            output.normal.data(), output.tangent.data());
                        vertices.push_back(output);
                    }
                    indices.push_back(found->second);
                }
            }
        }

        // The indexed fallback: the finest uniform cut with at most `budget`
        // triangles (the coarsest cut when none is that small), welded.
        void buildFallback(ModelClusterDag& dag, uint64_t budget) {
            const std::vector<CutStep> steps = cutSteps(dag);
            float threshold = steps.back().threshold;
            for (const CutStep& step : steps) {
                if (step.triangles <= budget) {
                    threshold = step.threshold;
                    break;
                }
            }
            cutMesh(dag, threshold, dag.fallbackVertices, dag.fallbackIndices);
        }

        // Puts the DAG in page order (coarsest level first, build order within
        // a level) and cuts it into pages of whole groups.
        ModelClusterDag paged(const ModelClusterDag& source) {
            std::vector<uint32_t> order(source.groups.size());
            for (uint32_t index = 0; index < order.size(); ++index) order[index] = index;
            std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b) {
                return source.groups[a].depth > source.groups[b].depth;
            });
            std::vector<uint32_t> moved(source.groups.size());
            ModelClusterDag dag;
            dag.levelCount = source.levelCount;
            dag.nodes = source.nodes;
            dag.clusters.reserve(source.clusters.size());
            dag.groups.reserve(source.groups.size());
            dag.vertices.reserve(source.vertices.size());
            dag.localIndices.reserve(source.localIndices.size());
            for (const uint32_t old : order) {
                ModelClusterGroup group = source.groups[old];
                moved[old] = static_cast<uint32_t>(dag.groups.size());
                const uint32_t firstCluster = group.firstCluster;
                group.firstCluster = static_cast<uint32_t>(dag.clusters.size());
                for (uint32_t item = 0; item < group.clusterCount; ++item) {
                    ModelCluster cluster = source.clusters[firstCluster + item];
                    const auto vertices = source.vertices.begin() + cluster.firstVertex;
                    const auto indices = source.localIndices.begin() + cluster.firstLocalIndex;
                    cluster.firstVertex = static_cast<uint32_t>(dag.vertices.size());
                    cluster.firstLocalIndex = static_cast<uint32_t>(dag.localIndices.size());
                    dag.vertices.insert(dag.vertices.end(), vertices,
                        vertices + cluster.vertexCount);
                    dag.localIndices.insert(dag.localIndices.end(), indices,
                        indices + cluster.triangleCount * 3u);
                    dag.clusters.push_back(cluster);
                }
                dag.groups.push_back(group);
            }
            for (ModelCluster& cluster : dag.clusters) {
                cluster.group = moved[cluster.group];
                if (cluster.refinedGroup != kNoModelClusterGroup)
                    cluster.refinedGroup = moved[cluster.refinedGroup];
            }
            for (ModelClusterNode& node : dag.nodes) {
                if (node.group != kNoModelClusterGroup) node.group = moved[node.group];
            }

            ModelClusterPage page;
            for (uint32_t index = 0; index < dag.groups.size(); ++index) {
                const ModelClusterGroup& group = dag.groups[index];
                uint32_t vertexCount = 0;
                uint32_t localIndexCount = 0;
                for (uint32_t item = 0; item < group.clusterCount; ++item) {
                    const ModelCluster& cluster = dag.clusters[group.firstCluster + item];
                    vertexCount += cluster.vertexCount;
                    localIndexCount += cluster.triangleCount * 3u;
                }
                if (modelClusterPageGpuBytes(group.clusterCount, localIndexCount,
                        vertexCount) > kModelClusterPageBytes) {
                    throw std::runtime_error("A cluster group exceeds the page size.");
                }
                const uint32_t limit = dag.pages.empty()
                    ? kModelClusterRootPageBytes : kModelClusterPageBytes;
                if (page.groupCount != 0 && modelClusterPageGpuBytes(
                        page.clusterCount + group.clusterCount,
                        page.localIndexCount + localIndexCount,
                        page.vertexCount + vertexCount) > limit) {
                    dag.pages.push_back(page);
                    page = {};
                }
                if (page.groupCount == 0) {
                    page.firstGroup = index;
                    page.firstCluster = group.firstCluster;
                    const ModelCluster& first = dag.clusters[group.firstCluster];
                    page.firstVertex = first.firstVertex;
                    page.firstLocalIndex = first.firstLocalIndex;
                }
                ++page.groupCount;
                page.clusterCount += group.clusterCount;
                page.vertexCount += vertexCount;
                page.localIndexCount += localIndexCount;
            }
            if (page.groupCount != 0) dag.pages.push_back(page);
            return dag;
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

        // The builder's own copy: simplification may move vertices in it.
        std::vector<CookedModelVertex> work(vertices.begin(), vertices.end());
        clodConfig config = clodDefaultConfig(settings.maxTriangles);
        config.max_vertices = settings.maxVertices;
        config.optimize_bounds = true;
        config.simplify_fallback_sloppy = settings.sloppyFallback != 0u;
        config.simplify_error_factor_sloppy = settings.sloppyErrorFactor;
        config.simplify_preserve_folds = settings.preserveFolds != 0u;
        config.simplify_permissive = settings.permissive != 0u;
        config.simplify_update = settings.updateVertices != 0u;
        config.simplify_dilate_borders = settings.preserveCoverage != 0u;
        config.simplify_dilate_passes = settings.preserveCoverage >= 2u ? 4 : 1;

        clodMesh mesh{};
        mesh.indices = localTriangleIndices.data();
        mesh.index_count = localTriangleIndices.size();
        mesh.vertex_count = vertices.size();
        mesh.vertex_positions = work.front().position.data();
        mesh.vertex_positions_stride = sizeof(CookedModelVertex);
        mesh.vertex_attributes = work.front().normal.data();
        mesh.vertex_attributes_stride = sizeof(CookedModelVertex);
        mesh.attribute_weights = kAttributeWeights;
        mesh.attribute_count = std::size(kAttributeWeights);
        mesh.attribute_protect_mask = kAttributeProtectMask;

        // The surface's orientation at each vertex: the area-weighted sum of
        // the original triangles' geometric normals around it. Simplified
        // levels keep original vertices (moved a little when updateVertices
        // is on), so every corner has one.
        std::vector<std::array<double, 3>> windingNormals;
        const auto triangleNormal = [&](uint32_t a, uint32_t b, uint32_t c) {
            const std::array<float, 3>& p0 = work[a].position;
            const std::array<float, 3>& p1 = work[b].position;
            const std::array<float, 3>& p2 = work[c].position;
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
                cluster.firstVertex = static_cast<uint32_t>(dag.vertices.size());
                cluster.vertexCount = static_cast<uint32_t>(vertexCount);
                cluster.firstLocalIndex = static_cast<uint32_t>(dag.localIndices.size());
                cluster.triangleCount = static_cast<uint32_t>(source.index_count / 3u);
                cluster.bounds = toBounds(source.bounds);
                cluster.bounds.error = 0.0f;
                cluster.coneAxis = { cone.cone_axis[0], cone.cone_axis[1],
                    cone.cone_axis[2] };
                cluster.coneCutoff = cone.cone_cutoff;
                // The cluster's own copy, taken now: a coarser level may move
                // these vertices later.
                const bool refit = settings.updateVertices != 0u && group.depth > 0;
                for (size_t vertex = 0; vertex < vertexCount; ++vertex) {
                    dag.vertices.push_back(packVertex(work[clusterVertices[vertex]], refit));
                }
                dag.localIndices.insert(dag.localIndices.end(), clusterTriangles,
                    clusterTriangles + source.index_count);
                dag.clusters.push_back(cluster);
            }
            if (dag.vertices.size() > std::numeric_limits<uint32_t>::max() ||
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
        ModelClusterDag result = paged(dag);
        if (settings.fallbackTriangleDivisor != 0u) {
            const uint64_t sourceTriangles = localTriangleIndices.size() / 3u;
            buildFallback(result, (std::max)(uint64_t{ kModelClusterFallbackMinTriangles },
                sourceTriangles / settings.fallbackTriangleDivisor));
        }
        return result;
    }

    std::vector<ModelClusterCutLevel> buildModelClusterCutLevels(const ModelClusterDag& dag,
        uint32_t maxLevels) {
        std::vector<ModelClusterCutLevel> levels;
        if (dag.clusters.empty()) return levels;
        const std::vector<CutStep> steps = cutSteps(dag);
        // The original geometry is the cut at threshold 0.
        uint64_t previous = steps.front().triangles;
        size_t next = 1;
        while (levels.size() < maxLevels && next < steps.size()) {
            // The finest cut with at most a quarter of the triangles; failing
            // that the coarsest, when it still removes a tenth.
            size_t chosen = steps.size();
            for (size_t index = next; index < steps.size(); ++index) {
                if (steps[index].triangles * 4u <= previous) {
                    chosen = index;
                    break;
                }
            }
            if (chosen == steps.size()) {
                if (steps.back().triangles * 10u > previous * 9u) break;
                chosen = steps.size() - 1u;
            }
            if (steps[chosen].triangles == 0) break;
            ModelClusterCutLevel level;
            level.error = steps[chosen].threshold;
            cutMesh(dag, level.error, level.vertices, level.indices);
            previous = steps[chosen].triangles;
            next = chosen + 1u;
            levels.push_back(std::move(level));
        }
        return levels;
    }

} // namespace Iridium
