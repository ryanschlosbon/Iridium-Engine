#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

// M8.7 candidate: merges the software rasterizer's texel buffer into a shadow
// view under the view's depth test, so hardware- and software-rasterized
// casters meet in one shadow map. The depth already carries its bias.

#define VGEO_SHADOW_PARAMETERS
#include "include/vgeo_common.glsl"

layout(std430, set = 5, binding = 8) buffer VgeoShadowTexels {
    uint values[];
} vgeoTexels;

void main() {
    uvec2 texel = uvec2(gl_FragCoord.xy);
    uint index = texel.y * vgeoShadow.softwareResolution + texel.x;
    uint bits = vgeoTexels.values[index];
    if (bits == 0xFFFFFFFFu) discard;
    // Consumed: empty again for the next view, so the buffer is never cleared
    // as a whole.
    vgeoTexels.values[index] = 0xFFFFFFFFu;
    gl_FragDepth = uintBitsToFloat(bits);
}
