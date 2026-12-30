#pragma once

// M8.3: the GPU layout of one primitive's cluster data inside a geometry
// arena's cluster stream. Shaders read it through the stream's device address
// (assets/shaders/include/vgeo_common.glsl mirrors these structs).
//
//   GeometryClusterHeader
//   GeometryClusterRecord[clusterCount]   a group's clusters are contiguous
//   uint32 vertexRefs[]     primitive-local vertex indices; the mesh shader
//                           adds the primitive's base vertex
//   uint8  localIndices[]   three per triangle, padded to four bytes
//   GeometryClusterNode[nodeCount]        traversal hierarchy (48 bytes each
//                                         since ABI 3: a culling sphere)
//   GeometryClusterGroup[groupCount]      each group's cluster range
//
// Traversal: nodes [0, levelCount) are the roots of one tree per DAG level.
// Descend into a node while its error projects above the threshold and its
// culling sphere is in view; a leaf names a group, whose clusters are then
// tested individually.
//
// Selection for a pixel threshold t: draw a cluster when the projected
// parentError is above t and the projected refinedError is at or below t.
// Every cluster of a group carries the same two spheres and errors, which is
// what keeps a cut through the hierarchy free of cracks.

#include <cstdint>

namespace Iridium {

    inline constexpr uint32_t GeometryClusterAbiVersion = 3;
    // parentError of a cluster whose group was not simplified further.
    inline constexpr float GeometryClusterRootError = 3.0e38f;

    struct GeometryClusterHeader {
        uint32_t clusterCount = 0;
        // Byte offsets from the start of the header.
        uint32_t vertexRefOffset = 0;
        uint32_t localIndexOffset = 0;
        uint32_t abiVersion = GeometryClusterAbiVersion;
        uint32_t nodeOffset = 0;
        uint32_t nodeCount = 0;
        uint32_t levelCount = 0;
        uint32_t groupOffset = 0;
    };
    static_assert(sizeof(GeometryClusterHeader) == 32);

    struct GeometryClusterRecord {
        // Centre and radius of the cluster's own triangles (culling).
        float boundsSphere[4]{};
        // Sphere and error of the finer group this cluster was simplified
        // from; the cluster's own sphere and zero for original geometry.
        float refinedSphere[4]{};
        // Sphere and error of this cluster's own group once simplified.
        float parentSphere[4]{};
        // Back-face cone axis and cutoff (cutoff 1: no usable cone).
        float coneAxisCutoff[4]{};
        float refinedError = 0.0f;
        float parentError = 0.0f;
        // Index of the first vertex reference; byte of the first local index.
        uint32_t vertexRefStart = 0;
        uint32_t localIndexStart = 0;
        // triangleCount | vertexCount << 8 (both at most 128).
        uint32_t counts = 0;
        // DAG level (0 is original geometry), for the LOD visualisation.
        uint32_t level = 0;
        uint32_t reserved[2]{};
    };
    static_assert(sizeof(GeometryClusterRecord) == 96);

    struct GeometryClusterNode {
        // Bounds and worst-case error of every group below this node.
        float sphere[4]{};
        float error = 0.0f;
        // Leaf: the group (else 0xFFFFFFFF). Internal: its children.
        uint32_t group = 0xffffffffu;
        uint32_t firstChild = 0;
        uint32_t childCount = 0;
        // Centre and radius of the triangles of every cluster below this
        // node (frustum and occlusion culling of the subtree).
        float cullSphere[4]{};
    };
    static_assert(sizeof(GeometryClusterNode) == 48);

    struct GeometryClusterGroup {
        uint32_t firstCluster = 0;
        uint32_t clusterCount = 0;
    };
    static_assert(sizeof(GeometryClusterGroup) == 8);

} // namespace Iridium
