#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

// M8.7 candidate: merges the software rasterizer's texel buffer into a shadow
// view under the view's depth test, so hardware- and software-rasterized
// casters meet in one shadow map. The depth already carries its bias.

#define VGEO_SHADOW_PARAMETERS
#include "include/vgeo_common.glsl"

layout(std430, set = 5, binding = 8) readonly buffer VgeoShadowTexels {
    uint values[];
} vgeoTexels;

void main() {
    uvec2 texel = uvec2(gl_FragCoord.xy);
    uint bits = vgeoTexels.values[texel.y * vgeoShadow.softwareResolution + texel.x];
    if (bits == 0xFFFFFFFFu) discard;
    gl_FragDepth = uintBitsToFloat(bits);
}
