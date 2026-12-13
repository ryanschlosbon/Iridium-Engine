#ifndef IRIDIUM_GPU_SCENE_GEOMETRY_ACCESS_GLSL
#define IRIDIUM_GPU_SCENE_GEOMETRY_ACCESS_GLSL

// M7.11b: vertex and index fetch through the geometry address table (set 4,
// binding 4; VulkanGeometryAddresses). Requires GL_EXT_buffer_reference and
// GL_EXT_buffer_reference_uvec2, and gpu_scene_records.glsl.
//
// Vertex ABI (src/renderer/rhi/Mesh.h, 72 bytes, tightly packed floats):
//   position 0-2, color 3-6, normal 7-9, uv0 10-11, tangent 12-15, uv1 16-17.
// Index type (geometry draw.w): 0 = uint16, 1 = uint32. uint16 streams are
// read as 32-bit words; the registry pads them to a 4-byte multiple.

struct GpuSceneGeometryAddresses { uvec2 vertices; uvec2 indices; };
layout(std430, set = 4, binding = 4) readonly buffer GeometryAddressTable {
    GpuSceneGeometryAddresses values[];
} geometryAddresses;

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer
    IridiumFloatStream { float values[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer
    IridiumUintStream { uint values[]; };

const uint IridiumVertexFloats = 18u;

struct IridiumVertex {
    vec3 position;
    vec4 color;
    vec3 normal;
    vec2 uv0;
    vec4 tangent;
    vec2 uv1;
};

uint iridiumFetchIndex(GpuSceneGeometryAddresses addresses, uint indexType,
    uint element) {
    IridiumUintStream stream = IridiumUintStream(addresses.indices);
    if (indexType == 0u) {
        uint word = stream.values[element >> 1u];
        return (element & 1u) != 0u ? word >> 16u : word & 0xffffu;
    }
    return stream.values[element];
}

IridiumVertex iridiumFetchVertex(GpuSceneGeometryAddresses addresses, uint vertex) {
    IridiumFloatStream stream = IridiumFloatStream(addresses.vertices);
    uint base = vertex * IridiumVertexFloats;
    IridiumVertex result;
    result.position = vec3(stream.values[base + 0u], stream.values[base + 1u],
        stream.values[base + 2u]);
    result.color = vec4(stream.values[base + 3u], stream.values[base + 4u],
        stream.values[base + 5u], stream.values[base + 6u]);
    result.normal = vec3(stream.values[base + 7u], stream.values[base + 8u],
        stream.values[base + 9u]);
    result.uv0 = vec2(stream.values[base + 10u], stream.values[base + 11u]);
    result.tangent = vec4(stream.values[base + 12u], stream.values[base + 13u],
        stream.values[base + 14u], stream.values[base + 15u]);
    result.uv1 = vec2(stream.values[base + 16u], stream.values[base + 17u]);
    return result;
}

#endif
