#ifndef IRIDIUM_VGEO_SOFTWARE_GLSL
#define IRIDIUM_VGEO_SOFTWARE_GLSL

// M8.6 (ADR-0019): the software cluster rasterizer's shared declarations.
// Requires vgeo_common.glsl.
//
// The per-pixel word: the depth's IEEE bits in the high half (depth is in
// [0,1], so the bits order as unsigned integers) and the triangle name in the
// low half, written with atomicMin so the nearest triangle wins and equal
// depths resolve to the smaller name whatever the thread order. All ones is an
// empty pixel.
//   name bits 0-19   entry in the pass's software list
//        bits 20-26  triangle within the cluster
//        bit 27      pass (0 first, 1 late)
//        bit 28      front facing
const uint VgeoSoftwareEntryBits = 20u;
const uint VgeoSoftwareEntryMask = (1u << VgeoSoftwareEntryBits) - 1u;
const uint VgeoSoftwarePassBit = 1u << 27u;
const uint VgeoSoftwareFrontBit = 1u << 28u;
const uint VgeoSoftwareEmpty = 0xFFFFFFFFu;
#include "vgeo_software_tiles.glsl"
// Clusters whose conservative screen rectangle is wider than this keep the
// hardware path: at eight sub-pixel bits the rasterizer's 32-bit edge
// functions hold offsets of up to about 90 pixels.
const float VgeoSoftwareMaxDiameter = 80.0;

uint vgeoSoftwareName(uint entry, uint triangle, uint pass, bool frontFacing) {
    return entry | (triangle << VgeoSoftwareEntryBits) |
        (pass != 0u ? VgeoSoftwarePassBit : 0u) |
        (frontFacing ? VgeoSoftwareFrontBit : 0u);
}

// True when a selected cluster goes to the compute rasterizer: opaque, wholly
// in front of the near plane and before the far plane (the software path does
// not clip in depth), small on screen, and made of small triangles. `clip` is
// its centre in clip space, `radius` its world radius.
bool vgeoSoftwareRoute(uint classIndex, uint triangleCount, vec4 clip, float radius,
        mat4 projection) {
    if ((vgeo.occlusion & 8u) == 0u || (classIndex & 1u) != 0u) return false;
    if (projection[2][3] == 0.0) return false;
    float nearestW = clip.w - radius;
    float farthestW = clip.w + radius;
    if (nearestW <= 1.0e-4) return false;
    float base = projection[2][2] / projection[2][3];
    float nearestDepth = base + projection[3][2] / nearestW;
    float farthestDepth = base + projection[3][2] / farthestW;
    if (!(nearestDepth > 0.0 && farthestDepth < 1.0)) return false;
    // The triangle-size estimate uses the plain projected diameter; the size
    // limit uses the conservative screen rectangle (off-axis stretch included).
    float focal = 0.5 * abs(projection[1][1]) * vgeo.viewportHeight;
    float diameter = 2.0 * radius * focal / nearestW;
    vec2 ndc = clip.xy / clip.w;
    vec2 halfExtent = radius * (abs(vec2(projection[0][0], projection[1][1])) + abs(ndc)) /
        nearestW;
    vec2 rectangle = halfExtent * vec2(float(vgeo.viewportWidth), vgeo.viewportHeight);
    return max(rectangle.x, rectangle.y) <= VgeoSoftwareMaxDiameter &&
        diameter <= vgeo.softwarePixels * sqrt(float(max(triangleCount, 1u)));
}

// Appends a cluster to the pass's software list. False when the list is full
// (the caller then draws it through the mesh path).
#define VGEO_SOFTWARE_APPEND(pass, entry, appended) \
    { \
        uint softwareSlot = atomicAdd(vgeoCounters.softwareCount[pass], 1u); \
        appended = softwareSlot < vgeo.softwareCapacity; \
        if (appended) \
            vgeoSoftwareList.values[(pass) * vgeo.softwareCapacity + softwareSlot] = entry; \
        else atomicAdd(vgeoCounters.softwareOverflow[pass], 1u); \
    }

#endif
