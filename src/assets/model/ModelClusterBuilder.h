#pragma once

// M8.2: cluster DAG for virtualized geometry. One primitive's triangles are
// split into clusters of at most 128 triangles and 128 vertices; groups of
// neighbouring clusters are simplified with their shared border locked and
// split into clusters again, level by level, until nothing reduces further.
// Any cut through the result that follows the selection rule below is a
// crack-free mesh.
//
// Every level indexes the primitive's own vertex stream: simplification only
// removes vertices, it never moves or creates one. A cluster is a list of
// stream vertices (vertexRefs) and uint8 triangles into that list.
//
// Selection rule for an error threshold t (object space, projected by the
// caller): draw a cluster when its own group's simplified error is above t
// and it either is original geometry or the group it was simplified from has
// an error at or below t.
//
// Built with meshoptimizer and its clusterlod.h (both MIT). Serial and
// deterministic: equal input gives equal output on any thread count.

#include "assets/model/ModelProduct.h"

#include <array>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

namespace Iridium {

    // Part of every cooked cluster product's key. Advance on any change to the
    // builder, its configuration or the pinned meshoptimizer revision.
    inline constexpr uint32_t ModelClusterBuilderAbiVersion = 3;

    inline constexpr uint32_t kNoModelClusterGroup = 0xffffffffu;
    inline constexpr uint32_t kModelClusterMaxTriangles = 128;
    inline constexpr uint32_t kModelClusterMaxVertices = 128;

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
        uint32_t firstVertexRef = 0;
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

    struct ModelClusterDag {
        // A cluster's index here is its stable id within the primitive.
        std::vector<ModelCluster> clusters;
        std::vector<ModelClusterGroup> groups;
        std::vector<ModelClusterNode> nodes;
        // Primitive-local vertex indices, vertexCount per cluster.
        std::vector<uint32_t> vertexRefs;
        std::vector<uint8_t> localIndices;
        uint32_t levelCount = 0;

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

} // namespace Iridium
