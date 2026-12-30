#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

// M8.6 (ADR-0019): the software raster merge's geometry: one instance per
// screen tile, a quad over the tile when the compute rasterizer marked it and
// nothing otherwise, so the merge reads only pixels that may hold something.

#include "include/vgeo_common.glsl"

layout(std430, set = 5, binding = 8) readonly buffer VgeoPixels {
    uint64_t values[];
} vgeoPixels;
#include "include/vgeo_software.glsl"

void main() {
    uvec2 extent = uvec2(vgeo.viewportWidth, uint(vgeo.viewportHeight));
    uint tile = uint(gl_InstanceIndex);
    uint64_t word = vgeoPixels.values[extent.x * extent.y + (tile >> 6u)];
    if (((word >> (tile & 63u)) & 1ul) == 0ul) {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    uint tilesX = vgeoSoftwareTiles(extent.x);
    uvec2 origin = uvec2(tile % tilesX, tile / tilesX) << VgeoSoftwareTileShift;
    gl_Position = vec4(vgeoSoftwareTileCorner(origin, uint(gl_VertexIndex), extent),
        0.0, 1.0);
}
