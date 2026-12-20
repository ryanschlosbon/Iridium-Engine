// M8.1: the triangle-order optimiser was rewritten to run in near-linear time.
// Cooked bytes must not change, so the original quadratic algorithm is kept
// here as the oracle and the production function must match it exactly.
#include "assets/model/GltfModelImporter.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <numeric>
#include <random>
#include <set>
#include <span>
#include <vector>

namespace {

    using namespace Iridium;

    std::array<uint32_t, 3> stableTriangleKey(std::span<const uint32_t> indices,
        uint32_t triangle) {
        const std::array<uint32_t, 3> a{ indices[triangle * 3], indices[triangle * 3 + 1],
            indices[triangle * 3 + 2] };
        const std::array<uint32_t, 3> b{ a[1], a[2], a[0] };
        const std::array<uint32_t, 3> c{ a[2], a[0], a[1] };
        return std::min({ a, b, c });
    }

    uint64_t simulatedVertexCacheMisses(std::span<const uint32_t> indices,
        std::span<const uint32_t> triangles) {
        std::vector<uint32_t> cache;
        uint64_t misses = 0;
        for (uint32_t triangle : triangles) {
            for (uint32_t corner = 0; corner < 3; ++corner) {
                const uint32_t vertex = indices[triangle * 3 + corner];
                const auto found = std::ranges::find(cache, vertex);
                if (found == cache.end()) ++misses;
                else cache.erase(found);
                cache.insert(cache.begin(), vertex);
                if (cache.size() > 32) cache.pop_back();
            }
        }
        return misses;
    }

    // The optimiser as it was before M8.1 (linear candidate scan).
    ModelTriangleOptimization oracle(std::span<const uint32_t> indices,
        std::span<const uint32_t> sourceTriangles, size_t vertexCount) {
        ModelTriangleOptimization result;
        std::set<std::array<uint32_t, 3>> uniqueTriangles;
        std::vector<uint32_t> filtered;
        std::vector<uint32_t> orderedSource(sourceTriangles.begin(), sourceTriangles.end());
        std::ranges::sort(orderedSource);
        for (uint32_t triangle : orderedSource) {
            if (uniqueTriangles.insert(stableTriangleKey(indices, triangle)).second)
                filtered.push_back(triangle);
            else
                ++result.redundantTriangleCount;
        }
        if (filtered.size() < 2) {
            result.sourceTriangleIndices = filtered;
            return result;
        }
        std::vector<std::vector<uint32_t>> adjacency(vertexCount);
        for (uint32_t filteredIndex = 0; filteredIndex < filtered.size(); ++filteredIndex) {
            const uint32_t triangle = filtered[filteredIndex];
            for (uint32_t corner = 0; corner < 3; ++corner)
                adjacency[indices[triangle * 3 + corner]].push_back(filteredIndex);
        }
        std::vector<bool> emitted(filtered.size(), false);
        std::vector<bool> candidatePresent(filtered.size(), false);
        std::vector<uint32_t> candidates;
        std::vector<uint32_t> cache;
        cache.reserve(32);
        std::vector<uint32_t> optimized;
        optimized.reserve(filtered.size());
        size_t nextUnemitted = 0;
        while (optimized.size() != filtered.size()) {
            while (nextUnemitted < emitted.size() &&
                emitted[nextUnemitted]) ++nextUnemitted;
            if (candidates.empty()) {
                candidates.push_back(
                    static_cast<uint32_t>(nextUnemitted));
                candidatePresent[nextUnemitted] = true;
            }
            size_t bestPosition = 0;
            uint32_t bestHits = 0;
            uint32_t bestTriangle = UINT32_MAX;
            for (size_t position = 0; position < candidates.size();
                    ++position) {
                const uint32_t candidate = candidates[position];
                if (emitted[candidate]) continue;
                const uint32_t triangle = filtered[candidate];
                uint32_t hits = 0;
                for (uint32_t corner = 0; corner < 3; ++corner) {
                    hits += std::ranges::find(cache,
                        indices[triangle * 3 + corner]) != cache.end();
                }
                if (hits > bestHits ||
                    (hits == bestHits && triangle < bestTriangle)) {
                    bestHits = hits;
                    bestTriangle = triangle;
                    bestPosition = position;
                }
            }
            const uint32_t selected = candidates[bestPosition];
            candidates[bestPosition] = candidates.back();
            candidates.pop_back();
            candidatePresent[selected] = false;
            if (emitted[selected]) continue;
            emitted[selected] = true;
            const uint32_t triangle = filtered[selected];
            optimized.push_back(triangle);
            for (uint32_t corner = 0; corner < 3; ++corner) {
                const uint32_t vertex = indices[triangle * 3 + corner];
                const auto found = std::ranges::find(cache, vertex);
                if (found != cache.end()) cache.erase(found);
                cache.insert(cache.begin(), vertex);
                if (cache.size() > 32) cache.pop_back();
                for (uint32_t adjacent : adjacency[vertex]) {
                    if (!emitted[adjacent] &&
                            !candidatePresent[adjacent]) {
                        candidates.push_back(adjacent);
                        candidatePresent[adjacent] = true;
                    }
                }
            }
        }

        const uint64_t originalMisses = simulatedVertexCacheMisses(indices, filtered);
        const uint64_t optimizedMisses = simulatedVertexCacheMisses(indices, optimized);
        if (optimizedMisses >= originalMisses) {
            result.sourceTriangleIndices = filtered;
            return result;
        }
        result.cacheMissesSaved = originalMisses - optimizedMisses;
        result.sourceTriangleIndices = optimized;
        return result;
    }

    bool matches(const std::vector<uint32_t>& indices, size_t vertexCount,
        const char* name) {
        std::vector<uint32_t> source(indices.size() / 3);
        std::iota(source.begin(), source.end(), 0u);
        const ModelTriangleOptimization expected = oracle(indices, source, vertexCount);
        const ModelTriangleOptimization actual =
            optimizeModelTriangleOrder(indices, source, vertexCount);
        const bool same = expected.sourceTriangleIndices == actual.sourceTriangleIndices &&
            expected.redundantTriangleCount == actual.redundantTriangleCount &&
            expected.cacheMissesSaved == actual.cacheMissesSaved;
        std::cout << (same ? "[pass] " : "[FAIL] ") << name << " ("
            << source.size() << " triangles)\n";
        return same;
    }

    std::vector<uint32_t> grid(uint32_t width, uint32_t height, std::mt19937& random,
        bool shuffle) {
        std::vector<std::array<uint32_t, 3>> triangles;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t a = y * (width + 1) + x;
                const uint32_t b = a + 1;
                const uint32_t c = a + width + 1;
                const uint32_t d = c + 1;
                triangles.push_back({ a, c, b });
                triangles.push_back({ b, c, d });
            }
        }
        if (shuffle) std::ranges::shuffle(triangles, random);
        std::vector<uint32_t> indices;
        for (const auto& triangle : triangles)
            indices.insert(indices.end(), triangle.begin(), triangle.end());
        return indices;
    }

} // namespace

int main() {
    std::mt19937 random(0x4d38u);
    int failures = 0;
    failures += !matches(grid(40, 30, random, false), 41 * 31, "ordered grid");
    failures += !matches(grid(64, 48, random, true), 65 * 49, "shuffled grid");
    failures += !matches(grid(200, 3, random, true), 201 * 4, "shuffled strip");
    {
        // Disconnected fans sharing one hub vertex each.
        std::vector<uint32_t> indices;
        uint32_t next = 0;
        for (uint32_t fan = 0; fan < 60; ++fan) {
            const uint32_t hub = next++;
            const uint32_t first = next;
            next += 9;
            for (uint32_t blade = 0; blade + 1 < 9; ++blade)
                indices.insert(indices.end(), { hub, first + blade, first + blade + 1 });
        }
        failures += !matches(indices, next, "fans");
    }
    for (uint32_t seed = 0; seed < 24; ++seed) {
        // Random soup: duplicates, rotated duplicates and degenerate triangles.
        std::mt19937 soup(seed);
        const uint32_t vertexCount = 12 + seed * 7;
        std::uniform_int_distribution<uint32_t> pick(0, vertexCount - 1);
        std::vector<uint32_t> indices;
        const uint32_t triangleCount = 80 + seed * 60;
        for (uint32_t triangle = 0; triangle < triangleCount; ++triangle) {
            const uint32_t a = pick(soup), b = pick(soup), c = pick(soup);
            indices.insert(indices.end(), { a, b, c });
            if (triangle % 11 == 0) indices.insert(indices.end(), { b, c, a });
            if (triangle % 17 == 0) indices.insert(indices.end(), { a, a, b });
        }
        failures += !matches(indices, vertexCount, "random soup");
    }
    {
        // A subset of triangles, given out of order.
        std::vector<uint32_t> indices = grid(30, 30, random, true);
        std::vector<uint32_t> source;
        for (uint32_t triangle = 0; triangle < indices.size() / 3; triangle += 2)
            source.push_back(triangle);
        std::ranges::shuffle(source, random);
        const ModelTriangleOptimization expected = oracle(indices, source, 31 * 31);
        const ModelTriangleOptimization actual =
            optimizeModelTriangleOrder(indices, source, 31 * 31);
        const bool same = expected.sourceTriangleIndices == actual.sourceTriangleIndices &&
            expected.cacheMissesSaved == actual.cacheMissesSaved;
        std::cout << (same ? "[pass] " : "[FAIL] ") << "subset\n";
        failures += !same;
    }
    return failures == 0 ? 0 : 1;
}
