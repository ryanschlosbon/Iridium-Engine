#ifndef IRIDIUM_VSM_RASTER_GLSL
#define IRIDIUM_VSM_RASTER_GLSL

// M7.8.2: what the page raster stages read (read-only: graphics stages do not write
// the residency state). Include after vsm_common.glsl.

layout(std430, set = VSM_SET, binding = 4) readonly buffer VsmPageRecords {
    VsmPageRecord pages[];
} vsmPages;
layout(std430, set = VSM_SET, binding = 5) readonly buffer VsmWork { uint words[]; } vsmWork;

#endif
