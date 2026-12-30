// glTF importer triangle topology: connected components, opaque triangle order
// and closed-topology analysis. Split from GltfModelImporter.cpp in M7.9.1c.3.
#include "assets/model/GltfImporterInternal.h"
#include "assets/model/GltfModelImporter.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Iridium {

    using namespace gltf_import;

    std::vector<TriangleConnectedComponent>
        findTriangleConnectedComponents(
            std::span<const uint32_t> triangleIndices) {
        if (triangleIndices.size() % 3 != 0) {
            throw std::invalid_argument(
                "Triangle component input must contain complete triangles.");
        }
        const uint32_t triangleCount = static_cast<uint32_t>(
            triangleIndices.size() / 3);
        std::vector<uint32_t> parents(triangleCount);
        std::iota(parents.begin(), parents.end(), 0u);
        const auto root = [&parents](uint32_t value) {
            while (parents[value] != value) {
                parents[value] = parents[parents[value]];
                value = parents[value];
            }
            return value;
        };
        const auto unite = [&parents, &root](uint32_t lhs, uint32_t rhs) {
            lhs = root(lhs);
            rhs = root(rhs);
            if (lhs == rhs) return;
            if (lhs > rhs) std::swap(lhs, rhs);
            parents[rhs] = lhs;
        };
        std::map<std::pair<uint32_t, uint32_t>, uint32_t> edgeOwners;
        for (uint32_t triangle = 0; triangle < triangleCount; ++triangle) {
            const std::array vertices{
                triangleIndices[triangle * 3],
                triangleIndices[triangle * 3 + 1],
                triangleIndices[triangle * 3 + 2],
            };
            for (uint32_t edge = 0; edge < 3; ++edge) {
                uint32_t first = vertices[edge];
                uint32_t second = vertices[(edge + 1) % 3];
                if (first == second) continue;
                if (first > second) std::swap(first, second);
                const auto [found, inserted] = edgeOwners.emplace(
                    std::pair{ first, second }, triangle);
                if (!inserted) unite(triangle, found->second);
            }
        }

        std::map<uint32_t, TriangleConnectedComponent> grouped;
        for (uint32_t triangle = 0; triangle < triangleCount; ++triangle) {
            const uint32_t componentRoot = root(triangle);
            auto [found, inserted] = grouped.try_emplace(componentRoot);
            if (inserted) found->second.sourceTriangleSeed = triangle;
            found->second.sourceTriangleIndices.push_back(triangle);
        }
        std::vector<TriangleConnectedComponent> result;
        result.reserve(grouped.size());
        for (auto& [ignored, component] : grouped) {
            (void)ignored;
            result.push_back(std::move(component));
        }
        std::ranges::sort(result, {},
            &TriangleConnectedComponent::sourceTriangleSeed);
        return result;
    }

    namespace {

        std::array<uint32_t, 3> stableTriangleKey(
            std::span<const uint32_t> indices, uint32_t triangle) {
            const std::array<uint32_t, 3> a{
                indices[triangle * 3], indices[triangle * 3 + 1],
                indices[triangle * 3 + 2] };
            const std::array<uint32_t, 3> b{ a[1], a[2], a[0] };
            const std::array<uint32_t, 3> c{ a[2], a[0], a[1] };
            return std::min({ a, b, c });
        }

        uint64_t simulatedVertexCacheMisses(
            std::span<const uint32_t> indices,
            std::span<const uint32_t> triangles) {
            constexpr size_t CacheSize = 32;
            std::vector<uint32_t> cache;
            cache.reserve(CacheSize);
            uint64_t misses = 0;
            for (uint32_t triangle : triangles) {
                for (uint32_t corner = 0; corner < 3; ++corner) {
                    const uint32_t vertex = indices[triangle * 3 + corner];
                    const auto found = std::ranges::find(cache, vertex);
                    if (found == cache.end()) ++misses;
                    else cache.erase(found);
                    cache.insert(cache.begin(), vertex);
                    if (cache.size() > CacheSize) cache.pop_back();
                }
            }
            return misses;
        }

    } // namespace

    namespace gltf_import {

        std::vector<uint32_t> optimizeOpaqueTriangleOrder(
            std::span<const uint32_t> indices,
            std::span<const uint32_t> sourceTriangles,
            size_t vertexCount,
            uint64_t& redundantTriangles,
            uint64_t& cacheMissesSaved) {
            std::set<std::array<uint32_t, 3>> uniqueTriangles;
            std::vector<uint32_t> filtered;
            filtered.reserve(sourceTriangles.size());
            std::vector<uint32_t> orderedSource(sourceTriangles.begin(),
                sourceTriangles.end());
            std::ranges::sort(orderedSource);
            for (uint32_t triangle : orderedSource) {
                if (uniqueTriangles.insert(
                        stableTriangleKey(indices, triangle)).second) {
                    filtered.push_back(triangle);
                }
                else {
                    ++redundantTriangles;
                }
            }
            if (filtered.size() < 2) return filtered;

            std::vector<std::vector<uint32_t>> adjacency(vertexCount);
            for (uint32_t filteredIndex = 0;
                    filteredIndex < filtered.size(); ++filteredIndex) {
                const uint32_t triangle = filtered[filteredIndex];
                for (uint32_t corner = 0; corner < 3; ++corner)
                    adjacency[indices[triangle * 3 + corner]].push_back(
                        filteredIndex);
            }
            // Greedy order: of the triangles adjacent to anything emitted so
            // far (the candidates), emit the one with the most corners in a
            // 32-entry most-recently-used vertex cache, lowest triangle first
            // on a tie. M8.1: the candidates used to be scanned linearly for
            // every emitted triangle, which took hours on a 35M-triangle scan.
            // Each triangle's hit count is now kept up to date as vertices
            // enter and leave the cache, and candidates wait in one min-heap
            // per hit count. The order produced is exactly the same.
            std::vector<bool> emitted(filtered.size(), false);
            std::vector<bool> candidatePresent(filtered.size(), false);
            std::vector<uint8_t> hits(filtered.size(), 0);
            using CandidateHeap = std::priority_queue<uint32_t,
                std::vector<uint32_t>, std::greater<uint32_t>>;
            std::array<CandidateHeap, 4> candidates;
            size_t candidateCount = 0;
            // filtered is ascending, so a lower candidate is a lower triangle.
            const auto addCandidate = [&](uint32_t candidate) {
                candidatePresent[candidate] = true;
                candidates[hits[candidate]].push(candidate);
                ++candidateCount;
            };
            const auto changeHits = [&](uint32_t vertex, int delta) {
                for (uint32_t adjacent : adjacency[vertex]) {
                    hits[adjacent] = static_cast<uint8_t>(hits[adjacent] + delta);
                    if (candidatePresent[adjacent]) {
                        candidates[hits[adjacent]].push(adjacent);
                    }
                }
            };
            std::vector<uint32_t> cache;
            cache.reserve(33);
            std::vector<uint32_t> optimized;
            optimized.reserve(filtered.size());
            size_t nextUnemitted = 0;
            while (optimized.size() != filtered.size()) {
                while (nextUnemitted < emitted.size() &&
                    emitted[nextUnemitted]) ++nextUnemitted;
                if (candidateCount == 0) {
                    addCandidate(static_cast<uint32_t>(nextUnemitted));
                }
                uint32_t selected = UINT32_MAX;
                for (size_t bucket = candidates.size(); bucket-- > 0 &&
                        selected == UINT32_MAX;) {
                    CandidateHeap& heap = candidates[bucket];
                    // Entries left behind by a hit-count change are stale.
                    while (!heap.empty() && (!candidatePresent[heap.top()] ||
                            hits[heap.top()] != bucket)) {
                        heap.pop();
                    }
                    if (!heap.empty()) {
                        selected = heap.top();
                        heap.pop();
                    }
                }
                candidatePresent[selected] = false;
                --candidateCount;
                emitted[selected] = true;
                const uint32_t triangle = filtered[selected];
                optimized.push_back(triangle);
                for (uint32_t corner = 0; corner < 3; ++corner) {
                    const uint32_t vertex = indices[triangle * 3 + corner];
                    const auto found = std::ranges::find(cache, vertex);
                    if (found != cache.end()) {
                        cache.erase(found);
                    } else {
                        changeHits(vertex, 1);
                    }
                    cache.insert(cache.begin(), vertex);
                    if (cache.size() > 32) {
                        const uint32_t evicted = cache.back();
                        cache.pop_back();
                        changeHits(evicted, -1);
                    }
                    for (uint32_t adjacent : adjacency[vertex]) {
                        if (!emitted[adjacent] &&
                                !candidatePresent[adjacent]) {
                            addCandidate(adjacent);
                        }
                    }
                }
            }
            const uint64_t originalMisses = simulatedVertexCacheMisses(
                indices, filtered);
            const uint64_t optimizedMisses = simulatedVertexCacheMisses(
                indices, optimized);
            if (optimizedMisses >= originalMisses) return filtered;
            cacheMissesSaved += originalMisses - optimizedMisses;
            return optimized;
        }

    } // namespace gltf_import

    ModelTriangleOptimization optimizeModelTriangleOrder(
        std::span<const uint32_t> triangleIndices,
        std::span<const uint32_t> sourceTriangleIndices,
        size_t vertexCount) {
        if (triangleIndices.size() % 3 != 0 ||
            std::ranges::any_of(sourceTriangleIndices,
                [&](uint32_t triangle) {
                    return triangle >= triangleIndices.size() / 3;
                })) {
            throw std::invalid_argument(
                "Triangle optimization input ranges are invalid.");
        }
        ModelTriangleOptimization result;
        result.sourceTriangleIndices = optimizeOpaqueTriangleOrder(
            triangleIndices, sourceTriangleIndices, vertexCount,
            result.redundantTriangleCount, result.cacheMissesSaved);
        return result;
    }

    ClosedTriangleTopologyAnalysis analyzeClosedTriangleTopology(
        std::span<const glm::vec3> positions,
        std::span<const uint32_t> triangleIndices,
        std::span<const uint32_t> sourceTriangleIndices) {
        if (triangleIndices.size() % 3 != 0) {
            throw std::invalid_argument(
                "Closed-topology input must contain complete triangles.");
        }
        ClosedTriangleTopologyAnalysis result;
        result.triangleCount = static_cast<uint32_t>(
            sourceTriangleIndices.size());
        if (sourceTriangleIndices.empty()) return result;

        glm::dvec3 boundsMin(std::numeric_limits<double>::max());
        glm::dvec3 boundsMax(std::numeric_limits<double>::lowest());
        for (uint32_t sourceTriangle : sourceTriangleIndices) {
            if (sourceTriangle >= triangleIndices.size() / 3) {
                throw std::invalid_argument(
                    "Closed-topology triangle index is outside the source span.");
            }
            for (uint32_t corner = 0; corner < 3; ++corner) {
                const uint32_t vertex = triangleIndices[
                    sourceTriangle * 3 + corner];
                if (vertex >= positions.size()) {
                    throw std::invalid_argument(
                        "Closed-topology vertex index is outside the position span.");
                }
                const glm::vec3 position = positions[vertex];
                if (!std::isfinite(position.x) ||
                    !std::isfinite(position.y) ||
                    !std::isfinite(position.z)) {
                    throw std::invalid_argument(
                        "Closed-topology positions must be finite.");
                }
                const glm::dvec3 point(position);
                boundsMin = glm::min(boundsMin, point);
                boundsMax = glm::max(boundsMax, point);
            }
        }
        const glm::dvec3 origin = (boundsMin + boundsMax) * 0.5;
        const double diagonal = glm::length(boundsMax - boundsMin);
        const double scale = (std::max)(diagonal, 1.0e-9);
        const double areaSquaredEpsilon = scale * scale * scale * scale *
            1.0e-20;
        const double volumeEpsilon = scale * scale * scale * 1.0e-12;

        struct EdgeUse {
            uint32_t count = 0;
            int32_t orientationBalance = 0;
        };
        std::map<std::pair<uint32_t, uint32_t>, EdgeUse> edges;
        double signedVolume = 0.0;
        for (uint32_t sourceTriangle : sourceTriangleIndices) {
            const std::array<uint32_t, 3> vertices{
                triangleIndices[sourceTriangle * 3],
                triangleIndices[sourceTriangle * 3 + 1],
                triangleIndices[sourceTriangle * 3 + 2],
            };
            if (vertices[0] == vertices[1] ||
                vertices[1] == vertices[2] ||
                vertices[2] == vertices[0]) {
                ++result.degenerateTriangleCount;
                continue;
            }
            const glm::dvec3 a = glm::dvec3(positions[vertices[0]]) - origin;
            const glm::dvec3 b = glm::dvec3(positions[vertices[1]]) - origin;
            const glm::dvec3 c = glm::dvec3(positions[vertices[2]]) - origin;
            const glm::dvec3 cross = glm::cross(b - a, c - a);
            if (glm::dot(cross, cross) <= areaSquaredEpsilon)
                ++result.degenerateTriangleCount;
            signedVolume += glm::dot(a, glm::cross(b, c)) / 6.0;

            for (uint32_t edge = 0; edge < 3; ++edge) {
                const uint32_t from = vertices[edge];
                const uint32_t to = vertices[(edge + 1) % 3];
                const auto key = (std::minmax)(from, to);
                EdgeUse& use = edges[{ key.first, key.second }];
                ++use.count;
                use.orientationBalance += from < to ? 1 : -1;
            }
        }
        for (const auto& [edge, use] : edges) {
            (void)edge;
            if (use.count == 1) {
                ++result.boundaryEdgeCount;
            }
            else if (use.count > 2) {
                ++result.nonManifoldEdgeCount;
            }
            else if (use.orientationBalance != 0) {
                ++result.inconsistentOrientationEdgeCount;
            }
        }
        result.signedVolume = std::abs(signedVolume) > volumeEpsilon
            ? signedVolume : 0.0;
        return result;
    }

} // namespace Iridium
