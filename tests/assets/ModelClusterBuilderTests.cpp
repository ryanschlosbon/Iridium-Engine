// M8.2: the cluster DAG respects its size limits, covers the source exactly at
// its finest level, is deterministic, has monotonic error, and every cut
// through it on a closed mesh is closed (no cracks).
// M8b.3 (ADR-0021): clusters own their vertices, so a vertex is identified by
// its position bits; the DAG is stored in pages of whole groups, and the
// coded child round-trips exactly and rejects damage.
#include "assets/model/ModelClusterBuilder.h"
#include "assets/model/ModelClusterProduct.h"
#include "assets/model/ModelClusterRuntime.h"
#include "renderer/rhi/GeometryClusters.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <iostream>
#include <map>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <vector>

namespace {

    using namespace Iridium;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition \
                    " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    struct Mesh {
        std::vector<CookedModelVertex> vertices;
        std::vector<uint32_t> indices;
    };

    // Closed, welded torus with a bumpy surface: every edge has two triangles.
    Mesh makeTorus(uint32_t majorSegments, uint32_t minorSegments) {
        Mesh mesh;
        const float tau = 6.28318530718f;
        for (uint32_t i = 0; i < majorSegments; ++i) {
            for (uint32_t j = 0; j < minorSegments; ++j) {
                const float u = tau * static_cast<float>(i) / static_cast<float>(majorSegments);
                const float v = tau * static_cast<float>(j) / static_cast<float>(minorSegments);
                const float bump = 0.04f * std::sin(9.0f * u) * std::sin(7.0f * v);
                const float tube = 0.6f + bump;
                const float ring = 2.0f + tube * std::cos(v);
                CookedModelVertex vertex;
                vertex.position = { ring * std::cos(u), tube * std::sin(v),
                    ring * std::sin(u) };
                vertex.normal = { std::cos(v) * std::cos(u), std::sin(v),
                    std::cos(v) * std::sin(u) };
                mesh.vertices.push_back(vertex);
            }
        }
        for (uint32_t i = 0; i < majorSegments; ++i) {
            for (uint32_t j = 0; j < minorSegments; ++j) {
                const uint32_t i1 = (i + 1u) % majorSegments;
                const uint32_t j1 = (j + 1u) % minorSegments;
                const uint32_t a = i * minorSegments + j;
                const uint32_t b = i1 * minorSegments + j;
                const uint32_t c = i1 * minorSegments + j1;
                const uint32_t d = i * minorSegments + j1;
                mesh.indices.insert(mesh.indices.end(), { a, c, b, a, d, c });
            }
        }
        return mesh;
    }

    // Open grid with a UV seam down the middle (duplicated vertices).
    Mesh makeSeamedGrid(uint32_t size) {
        Mesh mesh;
        for (uint32_t half = 0; half < 2u; ++half) {
            const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
            for (uint32_t y = 0; y <= size; ++y) {
                for (uint32_t x = 0; x <= size; ++x) {
                    CookedModelVertex vertex;
                    const float px = static_cast<float>(x + half * size) * 0.05f;
                    const float py = static_cast<float>(y) * 0.05f;
                    vertex.position = { px, 0.1f * std::sin(px * 3.0f) * std::cos(py * 2.0f), py };
                    vertex.normal = { 0.0f, 1.0f, 0.0f };
                    vertex.texCoord0 = { static_cast<float>(x) / static_cast<float>(size)
                        + static_cast<float>(half) * 4.0f,
                        static_cast<float>(y) / static_cast<float>(size) };
                    mesh.vertices.push_back(vertex);
                }
            }
            for (uint32_t y = 0; y < size; ++y) {
                for (uint32_t x = 0; x < size; ++x) {
                    const uint32_t a = base + y * (size + 1u) + x;
                    const uint32_t b = a + 1u;
                    const uint32_t c = a + size + 1u;
                    const uint32_t d = c + 1u;
                    mesh.indices.insert(mesh.indices.end(), { a, c, b, b, c, d });
                }
            }
        }
        return mesh;
    }

    using Triangle = std::array<uint32_t, 3>;

    Triangle canonical(uint32_t a, uint32_t b, uint32_t c) {
        // Rotation only, so winding is kept.
        if (a <= b && a <= c) return { a, b, c };
        if (b <= a && b <= c) return { b, c, a };
        return { c, a, b };
    }

    // A vertex's identity: its position bits (clusters share no vertex stream).
    using PositionIds = std::map<std::array<uint32_t, 3>, uint32_t>;

    uint32_t positionId(PositionIds& ids, const float* position) {
        std::array<uint32_t, 3> key;
        std::memcpy(key.data(), position, sizeof(key));
        return ids.try_emplace(key, static_cast<uint32_t>(ids.size())).first->second;
    }

    std::vector<Triangle> clusterTriangles(const ModelClusterDag& dag,
        const ModelCluster& cluster, PositionIds& ids) {
        std::vector<Triangle> triangles;
        for (uint32_t triangle = 0; triangle < cluster.triangleCount; ++triangle) {
            const uint8_t* local = &dag.localIndices[cluster.firstLocalIndex + triangle * 3u];
            triangles.push_back(canonical(
                positionId(ids, dag.vertices[cluster.firstVertex + local[0]].position),
                positionId(ids, dag.vertices[cluster.firstVertex + local[1]].position),
                positionId(ids, dag.vertices[cluster.firstVertex + local[2]].position)));
        }
        return triangles;
    }

    // The selection rule from ModelClusterBuilder.h with a uniform threshold.
    std::vector<Triangle> cut(const ModelClusterDag& dag, float threshold, PositionIds& ids) {
        std::vector<Triangle> triangles;
        for (const ModelCluster& cluster : dag.clusters) {
            const bool ownGroupTooCoarse =
                dag.groups[cluster.group].simplified.error > threshold;
            const bool fineEnough = cluster.refinedGroup == kNoModelClusterGroup ||
                dag.groups[cluster.refinedGroup].simplified.error <= threshold;
            if (!ownGroupTooCoarse || !fineEnough) continue;
            const std::vector<Triangle> own = clusterTriangles(dag, cluster, ids);
            triangles.insert(triangles.end(), own.begin(), own.end());
        }
        return triangles;
    }

    bool isClosed(const std::vector<Triangle>& triangles) {
        std::vector<uint64_t> edges;
        edges.reserve(triangles.size() * 3u);
        for (const Triangle& triangle : triangles) {
            for (uint32_t corner = 0; corner < 3u; ++corner) {
                const uint32_t a = triangle[corner];
                const uint32_t b = triangle[(corner + 1u) % 3u];
                edges.push_back((static_cast<uint64_t>(std::min(a, b)) << 32u) |
                    std::max(a, b));
            }
        }
        std::ranges::sort(edges);
        for (size_t item = 0; item < edges.size(); item += 2u) {
            if (item + 1u >= edges.size() || edges[item] != edges[item + 1u]) return false;
            if (item + 2u < edges.size() && edges[item + 2u] == edges[item]) return false;
        }
        return true;
    }

    bool checkStructure(const Mesh& mesh, const ModelClusterDag& dag,
        const ModelClusterBuildSettings& settings) {
        CHECK(!dag.clusters.empty());
        CHECK(dag.levelCount > 1u);
        CHECK(isValidModelClusterDag(dag));
        PositionIds ids;
        std::vector<Triangle> finest;
        for (size_t index = 0; index < dag.clusters.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            CHECK(cluster.triangleCount > 0u);
            CHECK(cluster.triangleCount <= settings.maxTriangles);
            CHECK(cluster.vertexCount <= settings.maxVertices);
            CHECK(cluster.firstVertex + cluster.vertexCount <= dag.vertices.size());
            CHECK(cluster.firstLocalIndex + cluster.triangleCount * 3u
                <= dag.localIndices.size());
            CHECK(cluster.group < dag.groups.size());
            const ModelClusterGroup& group = dag.groups[cluster.group];
            CHECK(index >= group.firstCluster &&
                index < group.firstCluster + group.clusterCount);
            for (uint32_t item = 0; item < cluster.triangleCount * 3u; ++item) {
                CHECK(dag.localIndices[cluster.firstLocalIndex + item] < cluster.vertexCount);
            }
            CHECK(cluster.bounds.radius > 0.0f);
            if (cluster.refinedGroup == kNoModelClusterGroup) {
                CHECK(group.depth == 0u);
                const std::vector<Triangle> own = clusterTriangles(dag, cluster, ids);
                finest.insert(finest.end(), own.begin(), own.end());
            } else {
                CHECK(cluster.refinedGroup < dag.groups.size());
                const ModelClusterGroup& refined = dag.groups[cluster.refinedGroup];
                CHECK(refined.depth + 1u == group.depth);
                // Monotonic error: a coarser group never reports less error.
                CHECK(group.simplified.error >= refined.simplified.error);
            }
        }
        // The finest level is exactly the source triangles.
        std::vector<Triangle> source;
        for (size_t item = 0; item < mesh.indices.size(); item += 3u) {
            source.push_back(canonical(
                positionId(ids, mesh.vertices[mesh.indices[item]].position.data()),
                positionId(ids, mesh.vertices[mesh.indices[item + 1u]].position.data()),
                positionId(ids, mesh.vertices[mesh.indices[item + 2u]].position.data())));
        }
        std::ranges::sort(source);
        std::ranges::sort(finest);
        CHECK(source == finest);

        // Hierarchy: one tree per level, each group in exactly one leaf, and a
        // parent's error covers its children.
        CHECK(dag.nodes.size() >= dag.levelCount);
        std::vector<uint32_t> leafUses(dag.groups.size(), 0u);
        for (const ModelClusterNode& node : dag.nodes) {
            if (node.group != kNoModelClusterGroup) {
                CHECK(node.group < dag.groups.size());
                ++leafUses[node.group];
                continue;
            }
            CHECK(node.firstChild + node.childCount <= dag.nodes.size());
            CHECK(node.childCount <= settings.hierarchyWidth);
            for (uint32_t child = 0; child < node.childCount; ++child) {
                CHECK(dag.nodes[node.firstChild + child].bounds.error <= node.bounds.error);
            }
        }
        // M8b.1 culling spheres: a leaf's encloses its group's cluster
        // spheres, an internal node's its children's.
        const auto encloses = [](const ModelClusterNode& node, const float* center,
                float radius) {
            const float dx = center[0] - node.cullCenter[0];
            const float dy = center[1] - node.cullCenter[1];
            const float dz = center[2] - node.cullCenter[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz) + radius <=
                node.cullRadius * 1.0001f + 1.0e-5f;
        };
        for (const ModelClusterNode& node : dag.nodes) {
            if (node.group != kNoModelClusterGroup) {
                const ModelClusterGroup& group = dag.groups[node.group];
                for (uint32_t item = 0; item < group.clusterCount; ++item) {
                    const ModelClusterBounds& bounds =
                        dag.clusters[group.firstCluster + item].bounds;
                    CHECK(encloses(node, bounds.center.data(), bounds.radius));
                }
                continue;
            }
            for (uint32_t child = 0; child < node.childCount; ++child) {
                const ModelClusterNode& source = dag.nodes[node.firstChild + child];
                CHECK(encloses(node, source.cullCenter.data(), source.cullRadius));
            }
        }
        for (const uint32_t uses : leafUses) CHECK(uses == 1u);

        // Pages: whole groups, within the size limits; the root page stops at
        // the root size unless its first group alone is larger.
        for (size_t index = 0; index < dag.pages.size(); ++index) {
            const ModelClusterPage& page = dag.pages[index];
            const uint64_t bytes = modelClusterPageGpuBytes(page.clusterCount,
                page.localIndexCount, page.vertexCount);
            CHECK(bytes <= kModelClusterPageBytes);
            if (index == 0 && page.groupCount > 1u) CHECK(bytes <= kModelClusterRootPageBytes);
        }
        // The coarsest level comes first: the root page holds the top group.
        CHECK(dag.groups.front().depth + 1u == dag.levelCount);

        // M8b.1 facing: no simplified triangle faces against the original
        // triangles' winding at all three of its corners. With vertices that
        // keep their source positions, a corner is found by its position.
        if (settings.updateVertices != 0u || settings.orientToSource == 0u) return true;
        const auto normalOf = [](const float* p0, const float* p1, const float* p2) {
            const double e0[3]{ double(p1[0]) - p0[0], double(p1[1]) - p0[1],
                double(p1[2]) - p0[2] };
            const double e1[3]{ double(p2[0]) - p0[0], double(p2[1]) - p0[1],
                double(p2[2]) - p0[2] };
            return std::array<double, 3>{ e0[1] * e1[2] - e0[2] * e1[1],
                e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0] };
        };
        std::vector<std::array<double, 3>> winding(ids.size());
        for (size_t corner = 0; corner + 2u < mesh.indices.size(); corner += 3u) {
            const float* positions[3]{ mesh.vertices[mesh.indices[corner]].position.data(),
                mesh.vertices[mesh.indices[corner + 1u]].position.data(),
                mesh.vertices[mesh.indices[corner + 2u]].position.data() };
            const std::array<double, 3> normal =
                normalOf(positions[0], positions[1], positions[2]);
            for (size_t item = 0; item < 3u; ++item)
                for (size_t axis = 0; axis < 3u; ++axis)
                    winding[positionId(ids, positions[item])][axis] += normal[axis];
        }
        const size_t sourceIds = ids.size();
        for (const ModelCluster& cluster : dag.clusters) {
            if (dag.groups[cluster.group].depth == 0u) continue;
            for (uint32_t triangle = 0; triangle < cluster.triangleCount; ++triangle) {
                const uint8_t* local = &dag.localIndices[cluster.firstLocalIndex + triangle * 3u];
                const float* positions[3]{
                    dag.vertices[cluster.firstVertex + local[0]].position,
                    dag.vertices[cluster.firstVertex + local[1]].position,
                    dag.vertices[cluster.firstVertex + local[2]].position };
                const std::array<double, 3> normal =
                    normalOf(positions[0], positions[1], positions[2]);
                uint32_t against = 0;
                for (const float* position : positions) {
                    const uint32_t id = positionId(ids, position);
                    // Every vertex is a source vertex when nothing moves.
                    CHECK(id < sourceIds);
                    const std::array<double, 3>& w = winding[id];
                    const double facing = normal[0] * w[0] + normal[1] * w[1] + normal[2] * w[2];
                    const double scale = std::sqrt((normal[0] * normal[0] + normal[1] * normal[1] +
                        normal[2] * normal[2]) * (w[0] * w[0] + w[1] * w[1] + w[2] * w[2]));
                    if (facing < -0.1 * scale) ++against;
                }
                CHECK(against < 3u);
            }
        }
        return true;
    }

    // Every cut through the DAG is closed, and it never grows as the
    // threshold rises.
    bool checkCuts(const Mesh& mesh, const ModelClusterDag& dag) {
        PositionIds ids;
        const size_t sourceTriangles = mesh.indices.size() / 3u;
        CHECK(cut(dag, 0.0f, ids).size() == sourceTriangles);
        const std::vector<Triangle> coarsest = cut(dag, 1.0e30f, ids);
        CHECK(!coarsest.empty());
        CHECK(coarsest.size() * 16u < sourceTriangles);
        CHECK(isClosed(coarsest));

        // Every distinct group error is a place where the cut changes; each
        // such cut must stay closed.
        std::vector<float> thresholds;
        for (const ModelClusterGroup& group : dag.groups) {
            if (group.simplified.error < FLT_MAX) thresholds.push_back(group.simplified.error);
        }
        std::ranges::sort(thresholds);
        const size_t step = std::max<size_t>(1u, thresholds.size() / 64u);
        size_t previous = sourceTriangles + 1u;
        for (size_t item = 0; item < thresholds.size(); item += step) {
            const std::vector<Triangle> triangles = cut(dag, thresholds[item], ids);
            CHECK(isClosed(triangles));
            CHECK(triangles.size() <= previous);
            previous = triangles.size();
        }
        return true;
    }

    bool testTorusStructureAndCuts() {
        const Mesh mesh = makeTorus(256, 192);
        const ModelClusterBuildSettings settings;
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices, settings);
        CHECK(checkStructure(mesh, dag, settings));
        CHECK(checkCuts(mesh, dag));

        // M8b.4: the indexed fallback is a closed, welded mesh within its
        // triangle budget, and coarser than the source.
        const size_t sourceTriangles = mesh.indices.size() / 3u;
        const size_t budget = std::max<size_t>(kModelClusterFallbackMinTriangles,
            sourceTriangles / settings.fallbackTriangleDivisor);
        CHECK(!dag.fallbackIndices.empty() && dag.fallbackIndices.size() % 3u == 0u);
        CHECK(dag.fallbackIndices.size() / 3u <= budget);
        CHECK(dag.fallbackVertices.size() < mesh.vertices.size());
        PositionIds ids;
        std::vector<Triangle> fallback;
        for (size_t corner = 0; corner < dag.fallbackIndices.size(); corner += 3u) {
            for (size_t item = 0; item < 3u; ++item)
                CHECK(dag.fallbackIndices[corner + item] < dag.fallbackVertices.size());
            fallback.push_back(canonical(
                positionId(ids, dag.fallbackVertices[dag.fallbackIndices[corner]].position.data()),
                positionId(ids,
                    dag.fallbackVertices[dag.fallbackIndices[corner + 1u]].position.data()),
                positionId(ids,
                    dag.fallbackVertices[dag.fallbackIndices[corner + 2u]].position.data())));
        }
        CHECK(isClosed(fallback));

        // M8b.5: the indexed LOD chain's levels are uniform cuts: closed, each
        // with at most a quarter of the triangles of the one before (the last
        // may be the coarsest cut instead), errors rising, the same every time.
        const std::vector<ModelClusterCutLevel> levels = buildModelClusterCutLevels(dag);
        CHECK(levels.size() >= 3u && levels.size() <= kModelClusterCutLevels);
        size_t previousTriangles = sourceTriangles;
        float previousError = 0.0f;
        for (size_t levelIndex = 0; levelIndex < levels.size(); ++levelIndex) {
            const ModelClusterCutLevel& level = levels[levelIndex];
            const size_t triangles = level.indices.size() / 3u;
            CHECK(triangles != 0 && level.indices.size() % 3u == 0u);
            CHECK(triangles * 4u <= previousTriangles ||
                (levelIndex + 1u == levels.size() && triangles * 10u <= previousTriangles * 9u));
            CHECK(level.error > 0.0f && level.error >= previousError);
            PositionIds levelIds;
            std::vector<Triangle> cut;
            for (size_t corner = 0; corner < level.indices.size(); corner += 3u) {
                for (size_t item = 0; item < 3u; ++item)
                    CHECK(level.indices[corner + item] < level.vertices.size());
                cut.push_back(canonical(
                    positionId(levelIds, level.vertices[level.indices[corner]].position.data()),
                    positionId(levelIds,
                        level.vertices[level.indices[corner + 1u]].position.data()),
                    positionId(levelIds,
                        level.vertices[level.indices[corner + 2u]].position.data())));
            }
            CHECK(isClosed(cut));
            previousTriangles = triangles;
            previousError = level.error;
        }
        const std::vector<ModelClusterCutLevel> again = buildModelClusterCutLevels(dag);
        CHECK(again.size() == levels.size());
        for (size_t levelIndex = 0; levelIndex < levels.size(); ++levelIndex) {
            CHECK(again[levelIndex].indices == levels[levelIndex].indices);
            CHECK(again[levelIndex].error == levels[levelIndex].error);
        }
        CHECK(buildModelClusterCutLevels(dag, 2u).size() == 2u);
        ModelClusterBuildSettings none;
        none.fallbackTriangleDivisor = 0;
        CHECK(buildModelClusterDag(mesh.vertices, mesh.indices, none).fallbackIndices.empty());
        return true;
    }

    // M8b.3: with the vertex update off every vertex keeps its source
    // position (the M8 behaviour), and cuts are closed all the same; with it
    // on, coarse levels hold vertices the source does not have.
    bool testVertexUpdateSwitch() {
        const Mesh mesh = makeTorus(160, 120);
        ModelClusterBuildSettings fixed;
        fixed.updateVertices = 0;
        const ModelClusterDag kept = buildModelClusterDag(mesh.vertices, mesh.indices, fixed);
        CHECK(checkStructure(mesh, kept, fixed));
        CHECK(checkCuts(mesh, kept));
        PositionIds ids;
        for (const CookedModelVertex& vertex : mesh.vertices)
            (void)positionId(ids, vertex.position.data());
        const size_t sourceIds = ids.size();
        for (const GeometryClusterVertex& vertex : kept.vertices)
            CHECK(positionId(ids, vertex.position) < sourceIds);
        const ModelClusterDag moved = buildModelClusterDag(mesh.vertices, mesh.indices);
        size_t fresh = 0;
        for (const GeometryClusterVertex& vertex : moved.vertices)
            fresh += positionId(ids, vertex.position) >= sourceIds ? 1u : 0u;
        CHECK(fresh > 0u);
        // Level 0 is the source either way, and moved vertices still close.
        for (const ModelCluster& cluster : moved.clusters) {
            if (cluster.refinedGroup != kNoModelClusterGroup) continue;
            for (uint32_t item = 0; item < cluster.vertexCount; ++item) {
                CHECK(positionId(ids, moved.vertices[cluster.firstVertex + item].position) <
                    sourceIds);
            }
        }
        CHECK(checkCuts(mesh, moved));
        return true;
    }

    // M8b.4: the selection rule with missing pages. Only the first
    // `residentPages` pages are resident; a cluster whose finer group's page
    // is absent is drawn in that group's place.
    std::vector<Triangle> cutResident(const ModelClusterDag& dag, float threshold,
        uint32_t residentPages, PositionIds& ids) {
        std::vector<uint32_t> groupPage(dag.groups.size());
        for (uint32_t page = 0; page < dag.pages.size(); ++page) {
            for (uint32_t item = 0; item < dag.pages[page].groupCount; ++item)
                groupPage[dag.pages[page].firstGroup + item] = page;
        }
        std::vector<Triangle> triangles;
        for (const ModelCluster& cluster : dag.clusters) {
            if (groupPage[cluster.group] >= residentPages) continue;
            const bool ownGroupTooCoarse =
                dag.groups[cluster.group].simplified.error > threshold;
            const bool fineEnough = cluster.refinedGroup == kNoModelClusterGroup ||
                dag.groups[cluster.refinedGroup].simplified.error <= threshold ||
                groupPage[cluster.refinedGroup] >= residentPages;
            if (!ownGroupTooCoarse || !fineEnough) continue;
            const std::vector<Triangle> own = clusterTriangles(dag, cluster, ids);
            triangles.insert(triangles.end(), own.begin(), own.end());
        }
        return triangles;
    }

    // Any prefix of the pages gives closed cuts at every threshold, and with
    // every page resident the rule is the ordinary one.
    bool testPartialResidency() {
        const Mesh mesh = makeTorus(256, 192);
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices);
        const uint32_t pages = static_cast<uint32_t>(dag.pages.size());
        CHECK(pages > 8u);
        PositionIds ids;
        std::vector<float> thresholds{ 0.0f, 1.0e30f };
        for (size_t index = 0; index < dag.groups.size(); index += dag.groups.size() / 12u + 1u) {
            if (dag.groups[index].simplified.error < FLT_MAX)
                thresholds.push_back(dag.groups[index].simplified.error);
        }
        for (const float threshold : thresholds) {
            CHECK(cutResident(dag, threshold, pages, ids).size() ==
                cut(dag, threshold, ids).size());
            size_t previous = 0;
            for (const uint32_t resident : { 1u, 2u, 3u, pages / 8u, pages / 3u,
                    pages / 2u, pages - 1u, pages }) {
                const std::vector<Triangle> triangles =
                    cutResident(dag, threshold, resident, ids);
                CHECK(!triangles.empty());
                CHECK(isClosed(triangles));
                // More pages never give a coarser cut.
                CHECK(triangles.size() >= previous);
                previous = triangles.size();
            }
        }
        return true;
    }

    // The 40-byte vertex: position and both texture coordinate sets exact,
    // directions within a hundredth of a degree, colour within half a step.
    bool testVertexPacking() {
        uint32_t state = 0x1234567u;
        const auto random = [&] {
            state = state * 1664525u + 1013904223u;
            return static_cast<float>(state >> 8u) / 16777216.0f * 2.0f - 1.0f;
        };
        float worst = 0.0f;
        for (int sample = 0; sample < 20000; ++sample) {
            float normal[3]{ random(), random(), random() };
            float tangent[4]{ random(), random(), random(), sample % 2 == 0 ? 1.0f : -1.0f };
            if (sample < 6) {
                for (int axis = 0; axis < 3; ++axis) normal[axis] = axis == sample / 2 ?
                    (sample % 2 == 0 ? 1.0f : -1.0f) : 0.0f;
            }
            const float nl = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] +
                normal[2] * normal[2]);
            const float tl = std::sqrt(tangent[0] * tangent[0] + tangent[1] * tangent[1] +
                tangent[2] * tangent[2]);
            if (nl < 0.05f || tl < 0.05f) continue;
            for (int axis = 0; axis < 3; ++axis) {
                normal[axis] /= nl;
                tangent[axis] /= tl;
            }
            const float position[3]{ random() * 100.0f, random(), random() * 0.001f };
            const float color[4]{ random() * 0.5f + 0.5f, 0.0f, 1.0f, 0.25f };
            const float uv0[2]{ random() * 37.0f, random() };
            const float uv1[2]{ random() * 0.5f + 0.5f, random() * 0.5f + 0.5f };
            const GeometryClusterVertex packed = packGeometryClusterVertex(position, color,
                normal, uv0, tangent, uv1);
            CHECK(std::memcmp(packed.position, position, 12) == 0);
            CHECK(std::memcmp(packed.texCoord0, uv0, 8) == 0);
            CHECK(std::memcmp(packed.texCoord1, uv1, 8) == 0);
            float outColor[4], outNormal[3], outTangent[4];
            unpackGeometryClusterVertex(packed, outColor, outNormal, outTangent);
            // The angle from the cross product: acos loses precision near 1.
            const auto angle = [](const float* x, const float* y) {
                const double cross[3]{ double(x[1]) * y[2] - double(x[2]) * y[1],
                    double(x[2]) * y[0] - double(x[0]) * y[2],
                    double(x[0]) * y[1] - double(x[1]) * y[0] };
                return static_cast<float>(std::atan2(std::sqrt(cross[0] * cross[0] +
                    cross[1] * cross[1] + cross[2] * cross[2]),
                    double(x[0]) * y[0] + double(x[1]) * y[1] + double(x[2]) * y[2]));
            };
            worst = std::max(worst, std::max(angle(outNormal, normal),
                angle(outTangent, tangent)));
            CHECK(outTangent[3] == tangent[3]);
            for (int channel = 0; channel < 4; ++channel)
                CHECK(std::abs(outColor[channel] - color[channel]) <= 0.5f / 255.0f + 1.0e-6f);
        }
        CHECK(worst < 1.75e-4f);   // a hundredth of a degree
        return true;
    }

    bool testSeamedGridStructure() {
        const Mesh mesh = makeSeamedGrid(96);
        const ModelClusterBuildSettings settings;
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices, settings);
        CHECK(checkStructure(mesh, dag, settings));
        PositionIds ids;
        CHECK(cut(dag, 0.0f, ids).size() == mesh.indices.size() / 3u);
        return true;
    }

    bool testSmallerClusters() {
        const Mesh mesh = makeTorus(128, 96);
        ModelClusterBuildSettings settings;
        settings.maxTriangles = 64;
        settings.maxVertices = 64;
        settings.hierarchyWidth = 4;
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices, settings);
        CHECK(checkStructure(mesh, dag, settings));
        return true;
    }

    bool testDeterminism() {
        const Mesh mesh = makeTorus(160, 120);
        const ModelClusterDag first = buildModelClusterDag(mesh.vertices, mesh.indices);
        const ModelClusterDag second = buildModelClusterDag(mesh.vertices, mesh.indices);
        CHECK(first == second);
        return true;
    }

    bool testEdgeCases() {
        CHECK(buildModelClusterDag({}, {}).clusters.empty());
        const Mesh mesh = makeTorus(16, 12);
        std::vector<uint32_t> broken = mesh.indices;
        broken[5] = static_cast<uint32_t>(mesh.vertices.size());
        bool threw = false;
        try {
            (void)buildModelClusterDag(mesh.vertices, broken);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
        std::stop_source stop;
        stop.request_stop();
        CHECK(buildModelClusterDag(mesh.vertices, mesh.indices, {}, stop.get_token())
            .clusters.empty());
        return true;
    }

    bool testEncodingRoundTrip() {
        const Mesh mesh = makeTorus(96, 64);
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices);
        CHECK(isValidModelClusterDag(dag));
        CHECK(dag.pages.size() > 1u);
        const std::vector<std::byte> bytes = encodeModelClusterDag(dag);
        const std::optional<ModelClusterDag> decoded = decodeModelClusterDag(bytes);
        CHECK(decoded && *decoded == dag);
        // The coded form is smaller than the vertices alone.
        CHECK(bytes.size() < dag.vertices.size() * sizeof(GeometryClusterVertex));
        // A truncated payload, trailing bytes and a damaged page are rejected.
        CHECK(!decodeModelClusterDag(std::span(bytes).first(bytes.size() - 1u)));
        std::vector<std::byte> longer = bytes;
        longer.push_back(std::byte{ 0 });
        CHECK(!decodeModelClusterDag(longer));
        std::vector<std::byte> damaged = bytes;
        damaged[damaged.size() - 9u] ^= std::byte{ 0x10 };
        CHECK(!decodeModelClusterDag(damaged));
        // M8b.4 ranged reads: the header gives the index's size; the index
        // alone decodes (with the payload's size) and carries its own
        // checksum; a page decodes from its own bytes.
        const std::optional<uint64_t> indexBytes = modelClusterIndexBytes(
            std::span(bytes).first(kModelClusterIndexHeaderBytes));
        CHECK(indexBytes && *indexBytes < bytes.size());
        const std::optional<ModelClusterIndex> index = readModelClusterIndex(
            std::span(bytes).first(static_cast<size_t>(*indexBytes)), bytes.size());
        CHECK(index && index->pages == dag.pages && index->codedOffset == *indexBytes);
        CHECK(index->fallbackIndices == dag.fallbackIndices);
        std::vector<std::byte> damagedIndex = bytes;
        damagedIndex[kModelClusterIndexHeaderBytes + 9u] ^= std::byte{ 0x01 };
        CHECK(!readModelClusterIndex(damagedIndex));
        const uint32_t lastPage = static_cast<uint32_t>(dag.pages.size() - 1u);
        const ModelClusterPageLocation& location = index->locations[lastPage];
        ModelClusterPageData page;
        CHECK(decodeModelClusterPage(*index, lastPage, std::span(bytes).subspan(
            static_cast<size_t>(index->codedOffset) + location.offset, location.size), page));
        CHECK(page.clusters.size() == dag.pages[lastPage].clusterCount);
        CHECK(std::memcmp(page.vertices.data(),
            dag.vertices.data() + dag.pages[lastPage].firstVertex,
            page.vertices.size() * sizeof(GeometryClusterVertex)) == 0);
        // Every parent is an earlier page, and every page but the root has one.
        for (uint32_t item = 1; item < index->pages.size(); ++item) {
            CHECK(index->parentOffsets[item + 1u] > index->parentOffsets[item]);
            for (uint32_t parent = index->parentOffsets[item];
                    parent < index->parentOffsets[item + 1u]; ++parent) {
                CHECK(index->parents[parent] < item);
            }
        }

        ModelClusterDag broken = dag;
        broken.clusters.front().group = static_cast<uint32_t>(dag.groups.size());
        CHECK(!isValidModelClusterDag(broken));
        broken = dag;
        std::swap(broken.pages[0], broken.pages[1]);
        CHECK(!isValidModelClusterDag(broken));
        return true;
    }

    bool testChildAndReferences() {
        const Mesh mesh = makeTorus(96, 64);
        AssetGuid::Bytes guidBytes{};
        guidBytes[0] = 0x4d;
        guidBytes[15] = 0x08;
        const AssetGuid guid(guidBytes);
        const CookTarget target{};
        const ModelClusterChildResult first = buildModelClusterChild(nullptr, target, guid,
            mesh.vertices, mesh.indices, {});
        CHECK(!first.reference.cookKey.empty());
        CHECK(first.reference.cookKey == first.child.cookKey);
        CHECK(first.reference.artifactHash == first.child.artifactHash);
        CHECK(!first.cacheHit && !first.child.alreadyStored);

        // The same child from eight threads at once: the builder has no
        // thread-count dependence.
        std::vector<ModelClusterChildResult> results(8);
        {
            std::vector<std::jthread> threads;
            for (ModelClusterChildResult& result : results) {
                threads.emplace_back([&] {
                    result = buildModelClusterChild(nullptr, target, guid,
                        mesh.vertices, mesh.indices, {});
                });
            }
        }
        for (const ModelClusterChildResult& result : results) {
            CHECK(result.child.bytes == first.child.bytes);
            CHECK(result.child.artifactHash == first.child.artifactHash);
        }

        // Settings and geometry are part of the key.
        ModelClusterBuildSettings smaller;
        smaller.maxTriangles = 64;
        smaller.maxVertices = 64;
        CHECK(modelClusterCookKey(guid, mesh.vertices, mesh.indices, smaller, target)
            != first.reference.cookKey);
        Mesh moved = mesh;
        moved.vertices.front().position[0] += 0.5f;
        CHECK(modelClusterCookKey(guid, moved.vertices, moved.indices, {}, target)
            != first.reference.cookKey);
        // Attributes the builder does not read still change the key, because
        // the whole vertex is hashed; a material edit changes no vertex.
        CHECK(modelClusterCookKey(guid, mesh.vertices, mesh.indices, {}, target)
            == first.reference.cookKey);

        CookedModelClusterReference reference = first.reference;
        reference.primitiveIndex = 3;
        const std::vector<CookedModelClusterReference> references{ reference, first.reference };
        std::vector<CookDiagnostic> diagnostics;
        const auto read = readModelClusterReferences(
            serializeModelClusterReferences(references), diagnostics);
        CHECK(read && *read == references && diagnostics.empty());
        std::vector<std::byte> truncated = serializeModelClusterReferences(references);
        truncated.pop_back();
        CHECK(!readModelClusterReferences(truncated, diagnostics));
        return true;
    }

    // M8b.3: the GPU layout is what the shaders assume: the index parts in
    // place, every cluster reachable through its page, its indices and
    // vertices where its record says, original clusters with zero refined
    // error, root clusters with the root sentinel, and every cluster of a
    // group carrying the same parent sphere and error.
    bool testGpuLayout() {
        const Mesh mesh = makeTorus(96, 64);
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices);
        std::vector<std::byte> stream(48);   // an earlier primitive's data
        const uint64_t offset = appendGeometryClusterBlob(stream, dag);
        CHECK(offset == 48u && stream.size() % 16u == 0u);
        const std::byte* base = stream.data() + offset;
        GeometryClusterHeader header;
        std::memcpy(&header, base, sizeof(header));
        CHECK(header.clusterCount == dag.clusters.size());
        CHECK(header.abiVersion == GeometryClusterAbiVersion);
        CHECK(header.nodeCount == dag.nodes.size() && header.levelCount == dag.levelCount);
        CHECK(header.nodeOffset == sizeof(header));
        CHECK(header.groupOffset ==
            header.nodeOffset + dag.nodes.size() * sizeof(GeometryClusterNode));
        CHECK(header.clusterPageOffset ==
            header.groupOffset + dag.groups.size() * sizeof(GeometryClusterGroup));
        CHECK(header.pageTableOffset ==
            header.clusterPageOffset + dag.clusters.size() * sizeof(uint32_t));
        std::vector<GeometryClusterGroup> groups(dag.groups.size());
        std::memcpy(groups.data(), base + header.groupOffset,
            groups.size() * sizeof(GeometryClusterGroup));
        for (size_t index = 0; index < groups.size(); ++index) {
            CHECK(groups[index].firstCluster == dag.groups[index].firstCluster);
            CHECK(groups[index].clusterCount == dag.groups[index].clusterCount);
        }
        std::vector<GeometryClusterPageEntry> pages(dag.pages.size());
        std::memcpy(pages.data(), base + header.pageTableOffset,
            pages.size() * sizeof(GeometryClusterPageEntry));
        std::vector<GeometryClusterRecord> records(dag.clusters.size());
        bool sawRoot = false;
        for (uint32_t index = 0; index < records.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            uint32_t pageIndex = 0;
            std::memcpy(&pageIndex, base + header.clusterPageOffset + index * 4u, 4);
            CHECK(pageIndex < pages.size());
            const ModelClusterPage& page = dag.pages[pageIndex];
            CHECK(index >= page.firstCluster && index < page.firstCluster + page.clusterCount);
            CHECK(pages[pageIndex].firstCluster == page.firstCluster);
            CHECK(pages[pageIndex].offset != 0u);
            const uint64_t pageOffset =
                uint64_t{ pages[pageIndex].offset } * GeometryClusterPageAlignment;
            CHECK(offset + pageOffset + modelClusterPageGpuBytes(page.clusterCount,
                page.localIndexCount, page.vertexCount) <= stream.size());
            const std::byte* pageBase = base + pageOffset;
            GeometryClusterRecord& record = records[index];
            std::memcpy(&record, pageBase + (index - page.firstCluster) * sizeof(record),
                sizeof(record));
            CHECK((record.counts & 0xffu) == cluster.triangleCount);
            CHECK(((record.counts >> 8u) & 0xffu) == cluster.vertexCount);
            CHECK(std::memcmp(pageBase + record.localIndexByte,
                dag.localIndices.data() + cluster.firstLocalIndex,
                cluster.triangleCount * 3u) == 0);
            CHECK(std::memcmp(pageBase + size_t{ record.vertexWord } * 4u,
                dag.vertices.data() + cluster.firstVertex,
                cluster.vertexCount * sizeof(GeometryClusterVertex)) == 0);
            CHECK(record.level == dag.groups[cluster.group].depth);
            CHECK(record.refinedError <= record.parentError);
            if (cluster.refinedGroup == kNoModelClusterGroup) {
                CHECK(record.refinedError == 0.0f);
                CHECK(record.refinedPage == GeometryClusterNoPage);
            } else {
                CHECK(record.refinedPage < dag.pages.size());
                const ModelClusterPage& refined = dag.pages[record.refinedPage];
                CHECK(cluster.refinedGroup >= refined.firstGroup &&
                    cluster.refinedGroup < refined.firstGroup + refined.groupCount);
                // A finer group never sits in an earlier page than the
                // cluster that refines to it.
                CHECK(record.refinedPage >= pageIndex);
            }
            sawRoot = sawRoot || record.parentError == GeometryClusterRootError;
        }
        for (size_t index = 0; index < records.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            const GeometryClusterRecord& first = records[dag.groups[cluster.group].firstCluster];
            CHECK(std::memcmp(records[index].parentSphere, first.parentSphere,
                sizeof(first.parentSphere)) == 0);
            CHECK(records[index].parentError == first.parentError);
        }
        CHECK(sawRoot);
        return true;
    }

} // namespace

    // M8b.5: a streamed primitive with a LOD chain starts the chain at its
    // first level within the fallback budget, and the finer meshes go.
    bool testStreamedChainFallback() {
        CookedModelProductData data;
        const uint32_t counts[4] = { 600000u, 150000u, 37500u, 9000u };
        CookedModelLodChain chain{ .basePrimitiveIndex = 0 };
        for (uint32_t level = 0; level < 4u; ++level) {
            CookedModelPrimitive primitive;
            primitive.firstVertex = data.vertices.size();
            primitive.vertexCount = counts[level] / 6u;
            primitive.firstIndex = data.indices.size();
            primitive.indexCount = counts[level];
            primitive.lodSection = kCookedModelLodSection;
            for (uint64_t item = 0; item < primitive.vertexCount; ++item) {
                CookedModelVertex vertex{};
                vertex.position = { static_cast<float>(level), static_cast<float>(item), 0.0f };
                data.vertices.push_back(vertex);
            }
            for (uint64_t item = 0; item < primitive.indexCount; ++item) {
                data.indices.push_back(static_cast<uint32_t>(
                    primitive.firstVertex + item % primitive.vertexCount));
            }
            data.manifest.primitives.push_back(primitive);
            chain.levels.push_back({ level, static_cast<float>(level) });
        }
        // An unrelated primitive keeps its mesh.
        CookedModelPrimitive other;
        other.firstVertex = data.vertices.size();
        other.vertexCount = 3;
        other.firstIndex = data.indices.size();
        other.indexCount = 3;
        for (uint32_t item = 0; item < 3u; ++item) {
            CookedModelVertex vertex{};
            vertex.position = { 9.0f, static_cast<float>(item), 0.0f };
            data.vertices.push_back(vertex);
            data.indices.push_back(static_cast<uint32_t>(other.firstVertex + item));
        }
        data.manifest.primitives.push_back(other);
        data.lodChains.push_back(chain);

        auto runtime = std::make_shared<CookedModelClusterRuntime>();
        runtime->ranges.push_back({ .primitiveIndex = 0,
            .stream = std::make_shared<ModelClusterStreamSource>() });
        data.clusterRuntime = runtime;
        CHECK(applyModelClusterFallbacks(data));
        const std::vector<CookedModelPrimitive>& primitives = data.manifest.primitives;
        // 9,000 indices is the first level within max(6,144, 600,000 / 64).
        CHECK(data.vertices.size() == 9000u / 6u + 3u);
        CHECK(data.indices.size() == 9000u + 3u);
        for (uint32_t level = 0; level < 4u; ++level) {
            CHECK(primitives[level].indexCount == 9000u);
            CHECK(primitives[level].vertexCount == 1500u);
            CHECK(primitives[level].firstVertex == primitives[3].firstVertex);
            CHECK(primitives[level].firstIndex == primitives[3].firstIndex);
        }
        for (uint64_t item = 0; item < 9000u; ++item) {
            const uint32_t index = data.indices[static_cast<size_t>(
                primitives[0].firstIndex + item)];
            CHECK(index >= primitives[0].firstVertex && index < primitives[0].firstVertex + 1500u);
            CHECK(data.vertices[index].position[0] == 3.0f);
        }
        CHECK(primitives[4].indexCount == 3u && primitives[4].vertexCount == 3u);
        CHECK(data.vertices[static_cast<size_t>(primitives[4].firstVertex)].position[0] == 9.0f);

        // Without streaming the chain is untouched.
        CookedModelProductData resident;
        resident.clusterRuntime = std::make_shared<CookedModelClusterRuntime>();
        CHECK(!applyModelClusterFallbacks(resident));
        return true;
    }

int main() {
    struct Test { const char* name; bool (*run)(); };
    const Test tests[] = {
        { "torus: structure, coverage and closed cuts", testTorusStructureAndCuts },
        { "seamed grid: structure and coverage", testSeamedGridStructure },
        { "64-triangle clusters", testSmallerClusters },
        { "vertex update switch", testVertexUpdateSwitch },
        { "40-byte vertex packing", testVertexPacking },
        { "partial residency: closed cuts", testPartialResidency },
        { "determinism", testDeterminism },
        { "empty, malformed and stopped builds", testEdgeCases },
        { "payload encoding round trip", testEncodingRoundTrip },
        { "child artifact and reference section", testChildAndReferences },
        { "GPU cluster layout", testGpuLayout },
        { "streamed chain starts at a coarse level", testStreamedChainFallback },
    };
    int failures = 0;
    for (const Test& test : tests) {
        bool passed = false;
        try {
            passed = test.run();
        } catch (const std::exception& error) {
            std::cerr << "  exception: " << error.what() << '\n';
        }
        std::cout << (passed ? "[pass] " : "[FAIL] ") << test.name << '\n';
        if (!passed) ++failures;
    }
    return failures == 0 ? 0 : 1;
}
