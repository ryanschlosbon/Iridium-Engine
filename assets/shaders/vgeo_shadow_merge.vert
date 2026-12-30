#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require

// M8.7 candidate: the shadow software merge's geometry, as vgeo_merge.vert:
// one instance per tile of the shadow view, a quad when the compute
// rasterizer marked the tile.

#define VGEO_SHADOW_PARAMETERS
#include "include/vgeo_common.glsl"

layout(std430, set = 5, binding = 8) readonly buffer VgeoShadowTexels {
    uint values[];
} vgeoTexels;
#include "include/vgeo_software_tiles.glsl"

void main() {
    uint resolution = vgeoShadow.softwareResolution;
    uint tile = uint(gl_InstanceIndex);
    uint word = vgeoTexels.values[resolution * resolution + (tile >> 5u)];
    if (((word >> (tile & 31u)) & 1u) == 0u) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    uint tilesX = vgeoSoftwareTiles(resolution);
    uvec2 origin = uvec2(tile % tilesX, tile / tilesX) << VgeoSoftwareTileShift;
    gl_Position = vec4(vgeoSoftwareTileCorner(origin, uint(gl_VertexIndex),
        uvec2(resolution)), 0.0, 1.0);
}
