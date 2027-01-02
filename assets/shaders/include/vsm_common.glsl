#ifndef IRIDIUM_VSM_COMMON_GLSL
#define IRIDIUM_VSM_COMMON_GLSL

// M7.8 / ADR-0022: virtual shadow map records shared by the residency passes and,
// later, page raster and sampling. The C++ mirror is renderer/rhi/VirtualShadowPages.h
// (keep the two in step).

const uint VsmPageTexels = 128u;
const uint VsmPagesPerAxis = 128u;
const uint VsmMipCount = 8u;
const uint VsmEntriesPerSlot = 21845u;
const uint VsmFallbackLevelOffset = 4u;

const uint VsmEntryPhysicalMask = 0xffffu;
const uint VsmEntryStepShift = 16u;
const uint VsmEntryStepMask = 0xfu;
const uint VsmEntryNoCoarser = 15u;
const uint VsmEntryPending = 1u << 29;
const uint VsmEntryAllocated = 1u << 30;
const uint VsmEntrySampleable = 1u << 31;

const uint VsmFreePageEntry = 0xffffffffu;

const uint VsmSlotActive = 1u << 0;
const uint VsmSlotReset = 1u << 1;
const uint VsmSlotDirectional = 1u << 2;

// Page classes of the eviction order: 0 is free, 1 .. VsmAgeBins are pages not
// requested this frame from oldest (1) to newest, VsmPageInUse is not available.
const uint VsmAgeBins = 15u;
const uint VsmPageClasses = VsmAgeBins + 1u;
const uint VsmPageInUse = 0xffffffffu;
// Request classes: fallback pages first.
const uint VsmRequestClasses = 2u;
// Elements per block of the count / prefix / scatter passes.
const uint VsmBlockElements = 1024u;
// Blocks per map slot in the request scan (21,845 entries).
const uint VsmSlotBlocks = 22u;

struct VsmSlot {
    mat4 worldToClip;
    ivec2 originPage;
    uint flags;
    uint lightIndex;
    float worldUnitsPerTexel;
    uint level;
    uint reserved0;
    uint reserved1;
};

struct VsmPageRecord {
    uint entry;
    uint lastRequestFrame;
    int pageX;
    int pageY;
};

// Statistics words (VirtualShadow::Statistics).
const uint VsmStatFrame = 0u;
const uint VsmStatRequested = 1u;
const uint VsmStatResident = 2u;
const uint VsmStatAllocated = 3u;
const uint VsmStatEvicted = 4u;
const uint VsmStatReleased = 5u;
const uint VsmStatPublished = 6u;
const uint VsmStatOverBudget = 7u;
const uint VsmStatFailed = 8u;
const uint VsmStatFallbackRequested = 9u;
const uint VsmStatCasterCommands = 10u;    // indexed caster commands written
const uint VsmStatCasterDeferred = 11u;    // dirty pages left pending for command capacity
const uint VsmStatCasterTruncated = 12u;   // commands dropped from an overfull first page
const uint VsmStatCasterTriangles = 13u;   // triangles of the indexed caster commands

#ifndef VSM_SET
#define VSM_SET 0
#endif

layout(std140, set = VSM_SET, binding = 0) uniform VsmFrameBlock {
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
    uint directionalLightSlot;   // light slot + 1 of the levels' light; 0: none
    vec4 cameraPosition;
    vec4 directionalFilter;      // tan(angular radius), filter taps, blocker taps, max texels
} vsmFrame;
layout(std430, set = VSM_SET, binding = 1) readonly buffer VsmSlots { VsmSlot slots[]; } vsmSlots;
layout(std430, set = VSM_SET, binding = 2) VSM_TABLE_ACCESS buffer VsmPageTable { uint entries[]; } vsmTable;

// The world page of a clip level's table cell: the page inside the window
// [origin, origin + 128) whose coordinates are congruent to the cell's.
ivec2 vsmCellWorldPage(ivec2 origin, uvec2 cell) {
    return origin + ivec2((cell - uvec2(origin)) & (VsmPagesPerAxis - 1u));
}
uint vsmToroidalIndex(ivec2 page) {
    uvec2 cell = uvec2(page) & (VsmPagesPerAxis - 1u);
    return cell.y * VsmPagesPerAxis + cell.x;
}
bool vsmPageInWindow(ivec2 origin, ivec2 page) {
    ivec2 local = page - origin;
    return local.x >= 0 && local.y >= 0 && local.x < int(VsmPagesPerAxis) &&
        local.y < int(VsmPagesPerAxis);
}

// Atlas NDC of a point of physical page `page`, `cell` in [0, 1]^2 across the page.
vec2 vsmTileNdc(uint page, vec2 cell) {
    vec2 tile = vec2(float(page % vsmFrame.poolTilesPerRow), float(page / vsmFrame.poolTilesPerRow));
    return (tile + cell) / vec2(float(vsmFrame.poolTilesPerRow), float(vsmFrame.poolTileRows)) *
        2.0 - 1.0;
}

#endif
