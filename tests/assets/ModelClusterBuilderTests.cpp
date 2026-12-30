// M8.2: the cluster DAG respects its size limits, covers the source exactly at
// its finest level, is deterministic, has monotonic error, and every cut
// through it on a closed mesh is closed (no cracks).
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

    std::vector<Triangle> clusterTriangles(const ModelClusterDag& dag,
        const ModelCluster& cluster) {
        std::vector<Triangle> triangles;
        for (uint32_t triangle = 0; triangle < cluster.triangleCount; ++triangle) {
            const uint8_t* local = &dag.localIndices[cluster.firstLocalIndex + triangle * 3u];
            triangles.push_back(canonical(
                dag.vertexRefs[cluster.firstVertexRef + local[0]],
                dag.vertexRefs[cluster.firstVertexRef + local[1]],
                dag.vertexRefs[cluster.firstVertexRef + local[2]]));
        }
        return triangles;
    }

    // The selection rule from ModelClusterBuilder.h with a uniform threshold.
    std::vector<Triangle> cut(const ModelClusterDag& dag, float threshold) {
        std::vector<Triangle> triangles;
        for (const ModelCluster& cluster : dag.clusters) {
            const bool ownGroupTooCoarse =
                dag.groups[cluster.group].simplified.error > threshold;
            const bool fineEnough = cluster.refinedGroup == kNoModelClusterGroup ||
                dag.groups[cluster.refinedGroup].simplified.error <= threshold;
            if (!ownGroupTooCoarse || !fineEnough) continue;
            const std::vector<Triangle> own = clusterTriangles(dag, cluster);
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
        std::vector<Triangle> finest;
        for (size_t index = 0; index < dag.clusters.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            CHECK(cluster.triangleCount > 0u);
            CHECK(cluster.triangleCount <= settings.maxTriangles);
            CHECK(cluster.vertexCount <= settings.maxVertices);
            CHECK(cluster.firstVertexRef + cluster.vertexCount <= dag.vertexRefs.size());
            CHECK(cluster.firstLocalIndex + cluster.triangleCount * 3u
                <= dag.localIndices.size());
            CHECK(cluster.group < dag.groups.size());
            const ModelClusterGroup& group = dag.groups[cluster.group];
            CHECK(index >= group.firstCluster &&
                index < group.firstCluster + group.clusterCount);
            for (uint32_t item = 0; item < cluster.vertexCount; ++item) {
                CHECK(dag.vertexRefs[cluster.firstVertexRef + item] < mesh.vertices.size());
            }
            for (uint32_t item = 0; item < cluster.triangleCount * 3u; ++item) {
                CHECK(dag.localIndices[cluster.firstLocalIndex + item] < cluster.vertexCount);
            }
            CHECK(cluster.bounds.radius > 0.0f);
            if (cluster.refinedGroup == kNoModelClusterGroup) {
                CHECK(group.depth == 0u);
                const std::vector<Triangle> own = clusterTriangles(dag, cluster);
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
            source.push_back(canonical(mesh.indices[item], mesh.indices[item + 1u],
                mesh.indices[item + 2u]));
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

        // M8b.1 facing: no simplified triangle faces against the original
        // triangles' winding at all three of its corners.
        const auto normalOf = [&](uint32_t a, uint32_t b, uint32_t c) {
            const auto& p0 = mesh.vertices[a].position;
            const auto& p1 = mesh.vertices[b].position;
            const auto& p2 = mesh.vertices[c].position;
            const double e0[3]{ double(p1[0]) - p0[0], double(p1[1]) - p0[1],
                double(p1[2]) - p0[2] };
            const double e1[3]{ double(p2[0]) - p0[0], double(p2[1]) - p0[1],
                double(p2[2]) - p0[2] };
            return std::array<double, 3>{ e0[1] * e1[2] - e0[2] * e1[1],
                e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0] };
        };
        std::vector<std::array<double, 3>> winding(mesh.vertices.size());
        for (size_t corner = 0; corner + 2u < mesh.indices.size(); corner += 3u) {
            const std::array<double, 3> normal = normalOf(mesh.indices[corner],
                mesh.indices[corner + 1u], mesh.indices[corner + 2u]);
            for (size_t item = 0; item < 3u; ++item)
                for (size_t axis = 0; axis < 3u; ++axis)
                    winding[mesh.indices[corner + item]][axis] += normal[axis];
        }
        for (const ModelCluster& cluster : dag.clusters) {
            if (dag.groups[cluster.group].depth == 0u || settings.orientToSource == 0u) continue;
            for (const Triangle& triangle : clusterTriangles(dag, cluster)) {
                const std::array<double, 3> normal =
                    normalOf(triangle[0], triangle[1], triangle[2]);
                uint32_t against = 0;
                for (const uint32_t corner : triangle) {
                    const std::array<double, 3>& w = winding[corner];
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

    bool testTorusStructureAndCuts() {
        const Mesh mesh = makeTorus(256, 192);
        const ModelClusterBuildSettings settings;
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices, settings);
        CHECK(checkStructure(mesh, dag, settings));

        const size_t sourceTriangles = mesh.indices.size() / 3u;
        CHECK(cut(dag, 0.0f).size() == sourceTriangles);
        const std::vector<Triangle> coarsest = cut(dag, 1.0e30f);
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
            const std::vector<Triangle> triangles = cut(dag, thresholds[item]);
            CHECK(isClosed(triangles));
            CHECK(triangles.size() <= previous);
            previous = triangles.size();
        }
        return true;
    }

    bool testSeamedGridStructure() {
        const Mesh mesh = makeSeamedGrid(96);
        const ModelClusterBuildSettings settings;
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices, settings);
        CHECK(checkStructure(mesh, dag, settings));
        CHECK(cut(dag, 0.0f).size() == mesh.indices.size() / 3u);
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
        CHECK(isValidModelClusterDag(dag, mesh.vertices.size()));
        const std::vector<std::byte> bytes = encodeModelClusterDag(dag);
        const std::optional<ModelClusterDag> decoded =
            decodeModelClusterDag(bytes, mesh.vertices.size());
        CHECK(decoded && *decoded == dag);
        // A vertex stream that is too short, a truncated payload and trailing
        // bytes are all rejected.
        CHECK(!decodeModelClusterDag(bytes, mesh.vertices.size() - 1u));
        CHECK(!decodeModelClusterDag(std::span(bytes).first(bytes.size() - 1u),
            mesh.vertices.size()));
        std::vector<std::byte> longer = bytes;
        longer.push_back(std::byte{ 0 });
        CHECK(!decodeModelClusterDag(longer, mesh.vertices.size()));
        ModelClusterDag broken = dag;
        broken.clusters.front().group = static_cast<uint32_t>(dag.groups.size());
        CHECK(!isValidModelClusterDag(broken, mesh.vertices.size()));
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

    // M8.3: the GPU layout is what the shaders assume: counts, offsets, the
    // vertex references and local indices in place, original clusters with
    // zero refined error, root clusters with the root sentinel, and every
    // cluster of a group carrying the same parent sphere and error.
    bool testGpuLayout() {
        const Mesh mesh = makeTorus(96, 64);
        const ModelClusterDag dag = buildModelClusterDag(mesh.vertices, mesh.indices);
        std::vector<std::byte> stream(48);   // an earlier primitive's data
        const uint64_t offset = appendGeometryClusterBlob(stream, dag);
        CHECK(offset == 48u && stream.size() % 16u == 0u);
        GeometryClusterHeader header;
        std::memcpy(&header, stream.data() + offset, sizeof(header));
        CHECK(header.clusterCount == dag.clusters.size());
        CHECK(header.abiVersion == GeometryClusterAbiVersion);
        CHECK(header.vertexRefOffset ==
            sizeof(header) + dag.clusters.size() * sizeof(GeometryClusterRecord));
        CHECK(header.localIndexOffset ==
            header.vertexRefOffset + dag.vertexRefs.size() * sizeof(uint32_t));
        CHECK(offset + header.localIndexOffset + dag.localIndices.size() <= stream.size());
        CHECK(header.nodeCount == dag.nodes.size() && header.levelCount == dag.levelCount);
        CHECK(header.nodeOffset >= header.localIndexOffset + dag.localIndices.size());
        CHECK(header.groupOffset ==
            header.nodeOffset + dag.nodes.size() * sizeof(GeometryClusterNode));
        CHECK(offset + header.groupOffset +
            dag.groups.size() * sizeof(GeometryClusterGroup) <= stream.size());
        std::vector<GeometryClusterGroup> groups(dag.groups.size());
        std::memcpy(groups.data(), stream.data() + offset + header.groupOffset,
            groups.size() * sizeof(GeometryClusterGroup));
        for (size_t index = 0; index < groups.size(); ++index) {
            CHECK(groups[index].firstCluster == dag.groups[index].firstCluster);
            CHECK(groups[index].clusterCount == dag.groups[index].clusterCount);
        }
        CHECK(std::memcmp(stream.data() + offset + header.vertexRefOffset,
            dag.vertexRefs.data(), dag.vertexRefs.size() * sizeof(uint32_t)) == 0);
        CHECK(std::memcmp(stream.data() + offset + header.localIndexOffset,
            dag.localIndices.data(), dag.localIndices.size()) == 0);
        std::vector<GeometryClusterRecord> records(dag.clusters.size());
        std::memcpy(records.data(), stream.data() + offset + sizeof(header),
            records.size() * sizeof(GeometryClusterRecord));
        bool sawRoot = false;
        for (size_t index = 0; index < records.size(); ++index) {
            const ModelCluster& cluster = dag.clusters[index];
            const GeometryClusterRecord& record = records[index];
            CHECK((record.counts & 0xffu) == cluster.triangleCount);
            CHECK(((record.counts >> 8u) & 0xffu) == cluster.vertexCount);
            CHECK(record.vertexRefStart == cluster.firstVertexRef);
            CHECK(record.localIndexStart == cluster.firstLocalIndex);
            CHECK(record.level == dag.groups[cluster.group].depth);
            CHECK(record.refinedError <= record.parentError);
            if (cluster.refinedGroup == kNoModelClusterGroup) CHECK(record.refinedError == 0.0f);
            sawRoot = sawRoot || record.parentError == GeometryClusterRootError;
            const GeometryClusterRecord& first = records[dag.groups[cluster.group].firstCluster];
            CHECK(std::memcmp(record.parentSphere, first.parentSphere,
                sizeof(record.parentSphere)) == 0);
            CHECK(record.parentError == first.parentError);
        }
        CHECK(sawRoot);
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    const Test tests[] = {
        { "torus: structure, coverage and closed cuts", testTorusStructureAndCuts },
        { "seamed grid: structure and coverage", testSeamedGridStructure },
        { "64-triangle clusters", testSmallerClusters },
        { "determinism", testDeterminism },
        { "empty, malformed and stopped builds", testEdgeCases },
        { "payload encoding round trip", testEncodingRoundTrip },
        { "child artifact and reference section", testChildAndReferences },
        { "GPU cluster layout", testGpuLayout },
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
