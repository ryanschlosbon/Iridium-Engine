#pragma once

// M8b.3 (ADR-0021): the GPU layout of one primitive's cluster data inside a
// geometry arena's cluster stream. Shaders read it through the stream's
// device address (assets/shaders/include/vgeo_common.glsl and
// vgeo_vertex.glsl mirror these structs).
//
//   GeometryClusterHeader
//   GeometryClusterNode[nodeCount]        traversal hierarchy
//   GeometryClusterGroup[groupCount]      each group's cluster range
//   uint32 clusterPages[clusterCount]     the page holding each cluster
//   GeometryClusterPageEntry[pageCount]   where each page is (0: not resident)
//   pages, each 16-byte aligned and self-contained:
//     GeometryClusterRecord[its clusters]
//     uint8  localIndices[]   three per triangle, padded to four bytes
//     GeometryClusterVertex[] each cluster's own vertices, contiguous
//
// Clusters are numbered in page order (coarsest level first); a cluster's
// index is its stable id within the primitive. Pages hold whole groups.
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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace Iridium {

    inline constexpr uint32_t GeometryClusterAbiVersion = 4;
    // parentError of a cluster whose group was not simplified further.
    inline constexpr float GeometryClusterRootError = 3.0e38f;
    inline constexpr uint32_t GeometryClusterNoPage = 0xffffffffu;
    // Page offsets are stored in units of this many bytes.
    inline constexpr uint32_t GeometryClusterPageAlignment = 16;

    struct GeometryClusterHeader {
        uint32_t clusterCount = 0;
        // Byte offsets from the start of the header.
        uint32_t pageTableOffset = 0;
        uint32_t clusterPageOffset = 0;
        uint32_t abiVersion = GeometryClusterAbiVersion;
        uint32_t nodeOffset = 0;
        uint32_t nodeCount = 0;
        uint32_t levelCount = 0;
        uint32_t groupOffset = 0;
    };
    static_assert(sizeof(GeometryClusterHeader) == 32);

    struct GeometryClusterPageEntry {
        // The page's offset from the primitive's page base (its own cluster
        // data when everything is resident, the page pool when streaming),
        // in units of GeometryClusterPageAlignment bytes; 0 when the page is
        // not resident.
        uint32_t offset = 0;
        uint32_t firstCluster = 0;
        // M8b.4 streaming: written by the selection each frame, the largest
        // priority (a positive float's bits) with which the frame used or
        // wanted the page; 0 when it did neither.
        uint32_t request = 0;
        // Nonzero when a caster view (a shadow map, a probe capture) of the
        // frame wanted the page while it was absent.
        uint32_t casterRequest = 0;
    };
    static_assert(sizeof(GeometryClusterPageEntry) == 16);

    // M8b.4: the page pool begins with a directory, so a reader holding only
    // the pool's address and a vertex's place in it (the visibility resolve's
    // debug views) can find the page and cluster. In 16-byte entries: this
    // header, `slotCount` slot entries, then `rootCount` root entries sorted by
    // start. Slot k is the GeometryClusterPoolSlotBytes at
    // slotStart * GeometryClusterPageAlignment + k * GeometryClusterPoolSlotBytes.
    inline constexpr uint32_t GeometryClusterPoolMagic = 0x4c504756u;   // "VGPL"
    inline constexpr uint32_t GeometryClusterPoolSlotBytes = 256u << 10u;
    struct GeometryClusterPoolHeader {
        // Never a GeometryClusterHeader's cluster count: tells the pool from
        // a primitive's own cluster data.
        uint32_t magic = GeometryClusterPoolMagic;
        uint32_t slotCount = 0;
        uint32_t slotStart = 0;
        uint32_t rootCount = 0;
    };
    // The page in a slot (stale once the page is evicted).
    struct GeometryClusterPoolSlot {
        uint32_t page = 0;
        uint32_t clusterCount = 0;
        uint32_t firstCluster = 0;
        uint32_t reserved = 0;
    };
    // A primitive's root page: its range in GeometryClusterPageAlignment units.
    struct GeometryClusterPoolRoot {
        uint32_t start = 0;
        uint32_t end = 0;
        uint32_t clusterCount = 0;
        uint32_t reserved = 0;
    };
    static_assert(sizeof(GeometryClusterPoolHeader) == 16 &&
        sizeof(GeometryClusterPoolSlot) == 16 && sizeof(GeometryClusterPoolRoot) == 16);

    // M8b.4: what a frame said about a page of a streamed primitive.
    struct GeometryClusterPageRequest {
        uint32_t table = 0;     // registerClusterPageTable's id
        uint32_t page = 0;
        float priority = 0.0f;
    };
    // The page pool's state for a streamer: its size, the serial of the frame
    // being built (a range withdrawn now may still be read up to and including
    // it), and the last serial the GPU has finished.
    struct GeometryClusterPagePoolState {
        uint64_t bytes = 0;
        uint64_t frameSerial = 0;
        uint64_t completedSerial = 0;
    };
    inline constexpr uint32_t GeometryClusterNoPageTable = 0xffffffffu;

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
        // From the start of the cluster's page: the 32-bit word of its first
        // vertex, and the byte of its first local index.
        uint32_t vertexWord = 0;
        uint32_t localIndexByte = 0;
        // triangleCount | vertexCount << 8 (both at most 128).
        uint32_t counts = 0;
        // DAG level (0 is original geometry), for the LOD visualisation.
        uint32_t level = 0;
        // The page of the finer group this cluster was simplified from
        // (GeometryClusterNoPage for original geometry).
        uint32_t refinedPage = GeometryClusterNoPage;
        uint32_t reserved = 0;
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

    // A cluster vertex, 40 bytes. Position and both texture coordinate sets
    // are exact; normal and tangent are octahedral; colour is 8 bits a
    // channel in [0,1].
    struct GeometryClusterVertex {
        float position[3]{};
        // Octahedral, snorm16 x in bits 0-15 and y in bits 16-31.
        uint32_t normal = 0;
        // Octahedral, snorm16 x in bits 0-15, snorm15 y in bits 16-30;
        // bit 31 set when the handedness is negative.
        uint32_t tangent = 0;
        float texCoord0[2]{};
        // unorm8 r, g, b, a from the low byte up.
        uint32_t color = 0xffffffffu;
        float texCoord1[2]{};

        bool operator==(const GeometryClusterVertex&) const = default;
    };
    static_assert(sizeof(GeometryClusterVertex) == 40);
    inline constexpr uint32_t GeometryClusterVertexWords = 10;

    namespace GeometryClusterDetail {
        inline void octahedral(const float* n, float& x, float& y) {
            const float sum = std::abs(n[0]) + std::abs(n[1]) + std::abs(n[2]);
            if (!(sum > 0.0f)) {
                x = 0.0f;
                y = 0.0f;
                return;
            }
            x = n[0] / sum;
            y = n[1] / sum;
            if (n[2] < 0.0f) {
                const float foldedX = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
                const float foldedY = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
                x = foldedX;
                y = foldedY;
            }
        }
        inline void unfold(float x, float y, float* n) {
            n[0] = x;
            n[1] = y;
            n[2] = 1.0f - std::abs(x) - std::abs(y);
            if (n[2] < 0.0f) {
                n[0] = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
                n[1] = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
            }
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            for (int axis = 0; axis < 3; ++axis) n[axis] /= length;
        }
        inline int32_t snorm(float value, float scale) {
            return static_cast<int32_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * scale));
        }
    }

    // normal: three floats; tangent: xyz and handedness; color: four floats.
    [[nodiscard]] inline GeometryClusterVertex packGeometryClusterVertex(
        const float* position, const float* color, const float* normal,
        const float* texCoord0, const float* tangent, const float* texCoord1) {
        GeometryClusterVertex vertex;
        std::memcpy(vertex.position, position, sizeof(vertex.position));
        std::memcpy(vertex.texCoord0, texCoord0, sizeof(vertex.texCoord0));
        std::memcpy(vertex.texCoord1, texCoord1, sizeof(vertex.texCoord1));
        float x = 0.0f, y = 0.0f;
        GeometryClusterDetail::octahedral(normal, x, y);
        vertex.normal =
            (static_cast<uint32_t>(GeometryClusterDetail::snorm(x, 32767.0f)) & 0xffffu) |
            ((static_cast<uint32_t>(GeometryClusterDetail::snorm(y, 32767.0f)) & 0xffffu) << 16u);
        GeometryClusterDetail::octahedral(tangent, x, y);
        vertex.tangent =
            (static_cast<uint32_t>(GeometryClusterDetail::snorm(x, 32767.0f)) & 0xffffu) |
            ((static_cast<uint32_t>(GeometryClusterDetail::snorm(y, 16383.0f)) & 0x7fffu) << 16u) |
            (tangent[3] < 0.0f ? 0x80000000u : 0u);
        vertex.color = 0;
        for (uint32_t channel = 0; channel < 4u; ++channel) {
            vertex.color |= static_cast<uint32_t>(std::lround(
                std::clamp(color[channel], 0.0f, 1.0f) * 255.0f)) << (channel * 8u);
        }
        return vertex;
    }

    // The values a shader decodes (tests and tools).
    inline void unpackGeometryClusterVertex(const GeometryClusterVertex& vertex,
        float* color, float* normal, float* tangent) {
        for (uint32_t channel = 0; channel < 4u; ++channel) {
            color[channel] = static_cast<float>((vertex.color >> (channel * 8u)) & 0xffu) / 255.0f;
        }
        GeometryClusterDetail::unfold(
            static_cast<float>(static_cast<int16_t>(vertex.normal & 0xffffu)) / 32767.0f,
            static_cast<float>(static_cast<int16_t>(vertex.normal >> 16u)) / 32767.0f, normal);
        // Sign-extend the 15-bit y.
        const int32_t y = static_cast<int32_t>((vertex.tangent >> 16u) << 17u) >> 17;
        GeometryClusterDetail::unfold(
            static_cast<float>(static_cast<int16_t>(vertex.tangent & 0xffffu)) / 32767.0f,
            static_cast<float>(y) / 16383.0f, tangent);
        tangent[3] = (vertex.tangent & 0x80000000u) != 0u ? -1.0f : 1.0f;
    }

} // namespace Iridium
