#ifndef IRIDIUM_VSM_SAMPLE_GLSL
#define IRIDIUM_VSM_SAMPLE_GLSL

// M7.8.3 / ADR-0022 sections 7 and 8: the one place shaders read virtual shadow
// pages. Every tap goes through the page table; a page that is not resident steps
// down to the nearest coarser resident page (the step count the propagation pass
// wrote), and a receiver with no resident page reports "unmapped" so the caller
// applies the light's budget fallback. No gl_FragCoord and no implicit derivatives:
// the caller passes what the lookup needs, so compute consumers can call it too.
//
// The including shader defines, before this file:
//   VSM_SAMPLE_SET            the descriptor set
//   VSM_SAMPLE_BINDING_POOL   sampler2D: the physical pool (D32)
//   VSM_SAMPLE_BINDING_FRAME  uniform block: VsmFrameBlock
//   VSM_SAMPLE_BINDING_SLOTS  storage buffer: VsmSlot[]
//   VSM_SAMPLE_BINDING_TABLE  storage buffer: uint page table
// The records mirror include/vsm_common.glsl (renderer/rhi/VirtualShadowPages.h).

const uint VsmSamplePagesPerAxis = 128u;
const uint VsmSamplePageTexels = 128u;
const uint VsmSampleEntriesPerSlot = 21845u;
const uint VsmSampleEntryPhysicalMask = 0xffffu;
const uint VsmSampleEntryStepShift = 16u;
const uint VsmSampleEntryStepMask = 0xfu;
const uint VsmSampleEntryNoCoarser = 15u;
const uint VsmSampleEntrySampleable = 1u << 31;

struct VsmSampleSlot {
    mat4 worldToClip;
    ivec2 originPage;
    uint flags;
    uint lightIndex;
    float worldUnitsPerTexel;
    uint level;
    uint reserved0;
    uint reserved1;
};

layout(set = VSM_SAMPLE_SET, binding = VSM_SAMPLE_BINDING_POOL) uniform sampler2D vsmSamplePool;
layout(std140, set = VSM_SAMPLE_SET, binding = VSM_SAMPLE_BINDING_FRAME) uniform VsmSampleFrame {
    uint frame;
    uint slotCount;
    uint poolPages;
    uint rasterBudgetPages;
    uint directionalFirstSlot;
    uint directionalLevelCount;
    uint directionalFirstLevel;
    float resolutionBias;
    float pixelAngle;
    uint poolTilesPerRow;
    uint poolTileRows;
    uint reserved1;
} vsmSampleFrame;
layout(std430, set = VSM_SAMPLE_SET, binding = VSM_SAMPLE_BINDING_SLOTS) readonly buffer
    VsmSampleSlots { VsmSampleSlot slots[]; } vsmSampleSlots;
layout(std430, set = VSM_SAMPLE_SET, binding = VSM_SAMPLE_BINDING_TABLE) readonly buffer
    VsmSampleTable { uint entries[]; } vsmSampleTable;

// What a lookup found (for the debug views as well as for filtering).
struct VsmSamplePage {
    bool mapped;          // a resident page covers the receiver
    uint level;           // index of the level sampled (after stepping down)
    uint requestedLevel;  // index of the level the density choice asked for
    ivec2 texel;          // pool texel of the receiver
    vec2 pageUv;          // position inside the page, [0, 1)^2
    float receiverDepth;  // the receiver's depth in the sampled level
    float depthPerMeter;  // depth units per metre along the light
    float worldUnitsPerTexel;
};

bool vsmSampleLevelCell(uint levelIndex, vec3 world, out vec2 cell, out float depth) {
    VsmSampleSlot slot = vsmSampleSlots.slots[vsmSampleFrame.directionalFirstSlot + levelIndex];
    vec4 clip = slot.worldToClip * vec4(world, 1.0);
    cell = (clip.xy * 0.5 + 0.5) * float(VsmSamplePagesPerAxis);
    depth = clip.z;
    return all(greaterThanEqual(cell, vec2(0.0))) &&
        all(lessThan(cell, vec2(float(VsmSamplePagesPerAxis))));
}

uint vsmSampleEntry(uint levelIndex, vec2 cell) {
    VsmSampleSlot slot = vsmSampleSlots.slots[vsmSampleFrame.directionalFirstSlot + levelIndex];
    uvec2 page = uvec2(slot.originPage + ivec2(floor(cell))) & (VsmSamplePagesPerAxis - 1u);
    return vsmSampleTable.entries[(vsmSampleFrame.directionalFirstSlot + levelIndex) *
        VsmSampleEntriesPerSlot + page.y * VsmSamplePagesPerAxis + page.x];
}

// The directional page for a receiver. `pixelFootprint` is the receiver's pixel size
// in metres (distance x radians per pixel), the density choice vsm_mark.comp makes.
VsmSamplePage vsmSampleDirectionalPage(vec3 world, float pixelFootprint) {
    VsmSamplePage result;
    result.mapped = false;
    result.level = 0u;
    result.requestedLevel = 0u;
    result.texel = ivec2(0);
    result.pageUv = vec2(0.0);
    result.receiverDepth = 0.0;
    result.depthPerMeter = 0.0;
    result.worldUnitsPerTexel = 0.0;
    uint levels = vsmSampleFrame.directionalLevelCount;
    if (levels == 0u) return result;
    float finest = vsmSampleSlots.slots[vsmSampleFrame.directionalFirstSlot].worldUnitsPerTexel;
    float choice = floor(log2(max(pixelFootprint, 1.0e-9) / finest) +
        vsmSampleFrame.resolutionBias);
    uint level = uint(clamp(choice, 0.0, float(levels - 1u)));
    vec2 cell;
    float depth;
    while (!vsmSampleLevelCell(level, world, cell, depth)) {
        if (level + 1u >= levels) return result;
        ++level;
    }
    result.requestedLevel = level;
    uint entry = vsmSampleEntry(level, cell);
    if ((entry & VsmSampleEntrySampleable) == 0u) {
        uint steps = (entry >> VsmSampleEntryStepShift) & VsmSampleEntryStepMask;
        if (steps == VsmSampleEntryNoCoarser || level + steps >= levels) return result;
        level += steps;
        if (!vsmSampleLevelCell(level, world, cell, depth)) return result;
        entry = vsmSampleEntry(level, cell);
        if ((entry & VsmSampleEntrySampleable) == 0u) return result;
    }
    VsmSampleSlot slot = vsmSampleSlots.slots[vsmSampleFrame.directionalFirstSlot + level];
    uint physical = entry & VsmSampleEntryPhysicalMask;
    vec2 tile = vec2(float(physical % vsmSampleFrame.poolTilesPerRow),
        float(physical / vsmSampleFrame.poolTilesPerRow));
    result.mapped = true;
    result.level = level;
    result.pageUv = fract(cell);
    result.texel = ivec2((tile + result.pageUv) * float(VsmSamplePageTexels));
    result.receiverDepth = depth;
    // Depth units per metre along the light: the length of the matrix's depth row.
    result.depthPerMeter = length(vec3(slot.worldToClip[0][2], slot.worldToClip[1][2],
        slot.worldToClip[2][2]));
    result.worldUnitsPerTexel = slot.worldUnitsPerTexel;
    return result;
}

// Hard (single tap) visibility with a bias of `biasTexels` texels of the level
// sampled. Returns -1 when no resident page covers the receiver. The first check of
// the pool's contents (M7.8.3); the production filter builds on the same lookup.
float vsmSampleDirectionalHard(vec3 world, float pixelFootprint, float biasTexels) {
    VsmSamplePage page = vsmSampleDirectionalPage(world, pixelFootprint);
    if (!page.mapped) return -1.0;
    float stored = texelFetch(vsmSamplePool, page.texel, 0).r;
    float bias = biasTexels * page.worldUnitsPerTexel * page.depthPerMeter;
    return page.receiverDepth - bias <= stored ? 1.0 : 0.0;
}

#endif
