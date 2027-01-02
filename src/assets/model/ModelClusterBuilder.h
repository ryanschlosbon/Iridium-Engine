#pragma once

// M8.2: cluster DAG for virtualized geometry. One primitive's triangles are
// split into clusters of at most 128 triangles and 128 vertices; groups of
// neighbouring clusters are simplified with their shared border locked and
// split into clusters again, level by level, until nothing reduces further.
// Any cut through the result that follows the selection rule below is a
// crack-free mesh.
//
// M8b.3 (ADR-0021): every cluster owns its vertices (40 bytes each,
// GeometryClusterVertex), stored contiguously in the order its uint8
// triangles address them; there is no shared vertex stream. Simplification
// may move the vertices a level keeps and refit their normals
// (updateVertices), so a coarse level carries values fitted to that level;
// vertices on a group's border are never changed, which keeps every cut
// crack-free. Groups, clusters, vertices and indices are stored in page
// order: coarsest level first, whole groups per page.
//
// Selection rule for an error threshold t (object space, projected by the
// caller): draw a cluster when its own group's simplified error is above t
// and it either is original geometry or the group it was simplified from has
// an error at or below t.
//
// Built with meshoptimizer and a project copy of its clusterlod.h (both MIT;
// src/vendor/clusterlod). Serial and
// deterministic: equal input gives equal output on any thread count.

#include "assets/model/ModelProduct.h"
#include "renderer/rhi/GeometryClusters.h"

#include <array>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

namespace Iridium {

    // Part of every cooked cluster product's key. Advance on any change to the
    // builder, its configuration or the pinned meshoptimizer revision.
    inline constexpr uint32_t ModelClusterBuilderAbiVersion = 7;

    inline constexpr uint32_t kNoModelClusterGroup = 0xffffffffu;
    inline constexpr uint32_t kModelClusterMaxTriangles = 128;
    inline constexpr uint32_t kModelClusterMaxVertices = 128;
    // A page's largest size as the GPU holds it (records, indices, vertices).
    // The first page of a primitive (its coarsest groups, always resident)
    // stops at the root size, but always holds at least one group.
    inline constexpr uint32_t kModelClusterPageBytes = 256u << 10u;
    inline constexpr uint32_t kModelClusterRootPageBytes = 64u << 10u;
    inline constexpr uint32_t kModelClusterFallbackMinTriangles = 2048;

    struct ModelClusterBuildSettings {
        // 128/128 is the default; 64/64 is the M8.8 alternative.
        uint32_t maxTriangles = kModelClusterMaxTriangles;
        uint32_t maxVertices = kModelClusterMaxVertices;
        // Children per node of the traversal hierarchy.
        uint32_t hierarchyWidth = 8;
        // When ordinary simplification cannot reduce a group (thin or
        // disconnected geometry), fall back to "sloppy" simplification, which
        // ignores topology; its error is multiplied by sloppyErrorFactor.
        // Off since M8b.1: it removes whole triangles at almost no reported
        // error (a flat floor of separately mapped tiles lost its border
        // tiles at an error of a micrometre), which opens holes in every
        // one-sided view. Without it a stuck group stays at its level, so the
        // coarsest cut of disconnected geometry keeps more triangles.
        uint32_t sloppyFallback = 0;
        float sloppyErrorFactor = 2.0f;
        // Keep fold lines between opposite-facing triangles (surfaces modelled
        // as coincident back-to-back sheets, leaves). Without it a
        // simplified level can lose one of the two sides at zero error.
        uint32_t preserveFolds = 0;
        // "Permissive" simplification collapses across attribute seams
        // (protected UV seams excepted), the library's default; off keeps
        // every seam.
        uint32_t permissive = 1;
        // M8b.1: simplification can leave a triangle facing against the
        // surface it replaces; its area grows level by level, which opens
        // holes wherever back faces are culled (lit patches under one-sided
        // shadow casters). With this on, a simplified triangle that faces
        // against the original triangles' winding at all three of its corners
        // is turned round. Level 0 is never changed.
        uint32_t orientToSource = 1;
        // M8b.3: let simplification move the vertices a level keeps and refit
        // their normals. Off: every vertex keeps its source values, as in M8.
        uint32_t updateVertices = 1;
        // M8b.4: the indexed fallback mesh (ModelClusterDag::fallbackVertices)
        // is the finest uniform cut of the DAG with at most the source's
        // triangle count divided by this, and never fewer than
        // kModelClusterFallbackMinTriangles when a finer cut has them. 0: none.
        uint32_t fallbackTriangleDivisor = 64;
        // M8b.5: keep covered area when simplification removes it (thin,
        // disconnected geometry: grass, leaves, wires). A simplified group
        // that lost up to three quarters of its open-border area has its
        // free border vertices moved outwards until the area is back, so the
        // survivors grow as the pieces thin out. Off by default: it moves
        // silhouettes, which is wrong for ordinary surfaces. 1: one
        // dilation per level (the library's own); 2: repeated until 98% of
        // the area is back (the cook setting's choice). Part of the child's
        // key only when on.
        uint32_t preserveCoverage = 0;

        bool operator==(const ModelClusterBuildSettings&) const = default;
    };

    struct ModelClusterBounds {
        std::array<float, 3> center{};
        float radius = 0.0f;
        // Object-space error. FLT_MAX on a group that was not simplified further.
        float error = 0.0f;

        bool operator==(const ModelClusterBounds&) const = default;
    };

    struct ModelCluster {
        // The group this cluster belongs to, and the finer group it was
        // simplified from (kNoModelClusterGroup for original geometry).
        uint32_t group = 0;
        uint32_t refinedGroup = kNoModelClusterGroup;
        uint32_t firstVertex = 0;
        uint32_t vertexCount = 0;
        // Three uint8 per triangle, starting at localIndices[firstLocalIndex].
        uint32_t firstLocalIndex = 0;
        uint32_t triangleCount = 0;
        // Culling sphere of the cluster's own triangles (error unused).
        ModelClusterBounds bounds;
        // Back-face cone: every triangle normal n satisfies
        // dot(n, coneAxis) >= coneCutoff. A cutoff of 1 means no usable cone.
        std::array<float, 3> coneAxis{};
        float coneCutoff = 1.0f;

        bool operator==(const ModelCluster&) const = default;
    };

    struct ModelClusterGroup {
        uint32_t depth = 0;
        uint32_t firstCluster = 0;
        uint32_t clusterCount = 0;
        // Bounds and error of this group's simplified replacement.
        ModelClusterBounds simplified;

        bool operator==(const ModelClusterGroup&) const = default;
    };

    // Traversal hierarchy: nodes [0, levelCount) are the roots of one tree per
    // DAG level. Descend while a node's projected error is above the
    // threshold; a leaf names one group.
    struct ModelClusterNode {
        // Level-of-detail bounds: the worst-case error of every group below.
        ModelClusterBounds bounds;
        uint32_t group = kNoModelClusterGroup; // leaf only
        uint32_t firstChild = 0;
        uint32_t childCount = 0;
        // M8b.1: a sphere around the triangles of every cluster below this
        // node, for frustum and occlusion culling of whole subtrees.
        std::array<float, 3> cullCenter{};
        float cullRadius = 0.0f;

        bool operator==(const ModelClusterNode&) const = default;
    };

    // Whole groups, and with them contiguous ranges of everything else.
    struct ModelClusterPage {
        uint32_t firstGroup = 0;
        uint32_t groupCount = 0;
        uint32_t firstCluster = 0;
        uint32_t clusterCount = 0;
        uint32_t firstVertex = 0;
        uint32_t vertexCount = 0;
        uint32_t firstLocalIndex = 0;
        uint32_t localIndexCount = 0;

        bool operator==(const ModelClusterPage&) const = default;
    };

    // The page's size as the GPU holds it.
    [[nodiscard]] constexpr uint64_t modelClusterPageGpuBytes(uint64_t clusterCount,
        uint64_t localIndexCount, uint64_t vertexCount) noexcept {
        return clusterCount * sizeof(GeometryClusterRecord) +
            ((localIndexCount + 3u) & ~uint64_t{ 3 }) +
            vertexCount * sizeof(GeometryClusterVertex);
    }

    struct ModelClusterDag {
        // A cluster's index here is its stable id within the primitive.
        std::vector<ModelCluster> clusters;
        std::vector<ModelClusterGroup> groups;
        std::vector<ModelClusterNode> nodes;
        // vertexCount per cluster, in cluster order.
        std::vector<GeometryClusterVertex> vertices;
        std::vector<uint8_t> localIndices;
        // Page 0 is the root page.
        std::vector<ModelClusterPage> pages;
        uint32_t levelCount = 0;
        // M8b.4: a coarse indexed mesh of the primitive: one uniform cut of
        // the DAG (so it has no cracks), welded. A streamed primitive draws it
        // wherever the indexed path draws the primitive, instead of keeping
        // its full-detail mesh resident.
        std::vector<CookedModelVertex> fallbackVertices;
        std::vector<uint32_t> fallbackIndices;

        bool operator==(const ModelClusterDag&) const = default;
    };

    // localTriangleIndices index into vertices. Returns an empty DAG for an
    // empty primitive or when stopToken is raised. Throws std::invalid_argument
    // on malformed input or settings.
    [[nodiscard]] ModelClusterDag buildModelClusterDag(
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelClusterBuildSettings& settings = {},
        std::stop_token stopToken = {});

    // M8b.5: uniform cuts of a DAG as indexed meshes, for the indexed path's
    // LOD chain, so both geometry paths simplify alike. Finest first; each
    // has at most a quarter of the triangles of the one before it (the first
    // at most a quarter of the original geometry: the chain adds about a
    // third to the mesh), and the last is the coarsest cut when that still
    // removes a tenth. `error` is the cut's threshold: the largest
    // simplification error of anything in it. A uniform cut is crack-free.
    struct ModelClusterCutLevel {
        std::vector<CookedModelVertex> vertices;
        std::vector<uint32_t> indices;
        float error = 0.0f;
    };
    inline constexpr uint32_t kModelClusterCutLevels = 6;
    [[nodiscard]] std::vector<ModelClusterCutLevel> buildModelClusterCutLevels(
        const ModelClusterDag& dag, uint32_t maxLevels = kModelClusterCutLevels);

} // namespace Iridium
