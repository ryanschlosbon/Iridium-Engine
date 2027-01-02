#ifndef IRIDIUM_VSM_WORK_GLSL
#define IRIDIUM_VSM_WORK_GLSL

// M7.8.1: bindings and the work-buffer layout of the residency passes (age, request
// scan, finalize, allocate, publish, propagate). Include after vsm_common.glsl.
//
// The work buffer is one array of uints. Its regions (offsets in words, fixed at
// creation and passed in VsmWorkLayout):
//   header         8 words: see VsmHeader*
//   pageClass      poolPages: the class of each physical page this frame
//   pageCounts     pageBlocks x VsmPageClasses: per block counts, then (after
//                  finalize) each block's first slot per class
//   available      poolPages: free pages, then pages from oldest to newest
//   requestCounts  requestBlocks x VsmRequestClasses
//   requests       requestCapacity: entry indices, fallback requests first
//   dirtyCounts    pageBlocks x VsmRequestClasses
//   dirty          poolPages: pending pages requested this frame (page indices),
//                  fallback pages first; the first VsmHeaderRaster are drawn

layout(std430, set = VSM_SET, binding = 3) buffer VsmStamps { uint values[]; } vsmStamps;
layout(std430, set = VSM_SET, binding = 4) buffer VsmPageRecords { VsmPageRecord pages[]; } vsmPages;
layout(std430, set = VSM_SET, binding = 5) buffer VsmWork { uint words[]; } vsmWork;
layout(std430, set = VSM_SET, binding = 6) buffer VsmStatistics { uint words[]; } vsmStats;

const uint VsmHeaderAvailable = 0u;       // pages in `available`
const uint VsmHeaderFree = 1u;            // of those, free pages
const uint VsmHeaderRequests = 2u;        // entries in `requests` (before capacity)
const uint VsmHeaderFallbackRequests = 3u;
const uint VsmHeaderDirty = 4u;           // pending pages requested this frame
const uint VsmHeaderFallbackDirty = 5u;
const uint VsmHeaderRaster = 6u;          // dirty pages drawn this frame
const uint VsmHeaderClearDraw = 8u;       // VkDrawIndirectCommand of the tile clear

struct VsmWorkLayout {
    uint pageClass;
    uint pageCounts;
    uint available;
    uint requestCounts;
    uint requests;
    uint requestCapacity;
    uint scanFirstSlot;       // request scan: the first slot scanned
    uint scanBlocksPerSlot;   // and the blocks scanned per slot
    uint dirtyCounts;
    uint dirty;
};

#endif
