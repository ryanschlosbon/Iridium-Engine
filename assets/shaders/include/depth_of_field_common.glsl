#ifndef IRIDIUM_DEPTH_OF_FIELD_COMMON_GLSL
#define IRIDIUM_DEPTH_OF_FIELD_COMMON_GLSL

// M9c C8: the push constants shared by depth_of_field_setup.comp and
// depth_of_field_gather.comp (C++ DepthOfFieldPushConstants, 64 bytes).
layout(push_constant) uniform DepthOfFieldPushConstants {
    vec4 extent;   // xy size, zw 1 / size
    vec4 lens;     // x radius scale (px), y focus distance (m), z max radius K (px),
                   // w the aperture shape's area at unit circumradius
    vec4 shape;    // x blades (< 3: circle), y curvature, z rotation (rad), w rings
    uvec4 control; // x setup: mode; gather: bit 0 temporal noise (before TAA, C8b),
                   // bits 1-31 the jitter sequence index; y tile size K, zw tiles
} push;

const float Pi = 3.14159265358979;

#endif
