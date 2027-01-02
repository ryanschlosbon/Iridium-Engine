#version 460

// M7.8.2: clears the pool tiles of the pages drawn this frame to the far depth. One
// instance per dirty page (an indirect draw whose instance count the residency pass
// wrote), a quad over the tile at depth 1 with the depth test always passing.

#define VSM_TABLE_ACCESS readonly
#include "include/vsm_common.glsl"
#include "include/vsm_raster.glsl"

layout(push_constant) uniform Parameters {
    uint dirty;   // first word of the dirty list in the work buffer
} parameters;

void main() {
    uint page = vsmWork.words[parameters.dirty + uint(gl_InstanceIndex)];
    vec2 corner = vec2(
        (gl_VertexIndex == 1 || gl_VertexIndex == 4 || gl_VertexIndex == 5) ? 1.0 : 0.0,
        (gl_VertexIndex == 2 || gl_VertexIndex == 3 || gl_VertexIndex == 5) ? 1.0 : 0.0);
    gl_Position = vec4(vsmTileNdc(page, corner), 1.0, 1.0);
}
