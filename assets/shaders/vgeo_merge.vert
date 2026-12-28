#version 460

// M8.6 (ADR-0019): the full-screen triangle of the software raster merge.

void main() {
    vec2 position = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0;
    gl_Position = vec4(position, 0.0, 1.0);
}
