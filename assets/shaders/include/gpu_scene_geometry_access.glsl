#ifndef IRIDIUM_GPU_SCENE_GEOMETRY_ACCESS_GLSL
#define IRIDIUM_GPU_SCENE_GEOMETRY_ACCESS_GLSL

// M7.11b: vertex fetch through the geometry address table (set 4, binding 4;
// VulkanGeometryAddresses). Requires GL_EXT_buffer_reference and
// GL_EXT_buffer_reference_uvec2, and gpu_scene_records.glsl.
//
// Vertex ABI (src/renderer/rhi/Mesh.h, 72 bytes, tightly packed floats):
//   position 0-2, color 3-6, normal 7-9, uv0 10-11, tangent 12-15, uv1 16-17.

struct GpuSceneGeometryAddresses { uvec2 vertices; uvec2 indices; };
layout(std430, set = 4, binding = 4) readonly buffer GeometryAddressTable {
    GpuSceneGeometryAddresses values[];
} geometryAddresses;

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer
    IridiumFloatStream { float values[]; };

const uint IridiumVertexFloats = 18u;

// M8.8 candidate (ADR-0020, proposed): bit 0 of a geometry's vertex address
// marks the compact stream (renderer/rhi/CompactVertex.h, nine words a vertex):
// position fp32 x3, normal octahedral snorm16 x2, tangent octahedral
// snorm16 + snorm15 with the handedness in bit 31, uv0 fp32 x2, colour unorm8
// x4, uv1 fp16 x2.
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer
    IridiumWordStream { uint values[]; };
const uint IridiumCompactVertexWords = 9u;

vec3 iridiumCompactDirection(vec2 octahedral) {
    vec3 direction = vec3(octahedral, 1.0 - abs(octahedral.x) - abs(octahedral.y));
    float fold = max(-direction.z, 0.0);
    direction.x += direction.x >= 0.0 ? -fold : fold;
    direction.y += direction.y >= 0.0 ? -fold : fold;
    return normalize(direction);
}

struct IridiumVertex {
    vec3 position;
    vec4 color;
    vec3 normal;
    vec2 uv0;
    vec4 tangent;
    vec2 uv1;
};

IridiumVertex iridiumFetchVertex(GpuSceneGeometryAddresses addresses, uint vertex) {
    if ((addresses.vertices.x & 1u) != 0u) {
        IridiumWordStream words = IridiumWordStream(
            uvec2(addresses.vertices.x & ~1u, addresses.vertices.y));
        uint first = vertex * IridiumCompactVertexWords;
        IridiumVertex compact;
        compact.position = vec3(uintBitsToFloat(words.values[first]),
            uintBitsToFloat(words.values[first + 1u]),
            uintBitsToFloat(words.values[first + 2u]));
        compact.normal = iridiumCompactDirection(unpackSnorm2x16(words.values[first + 3u]));
        uint tangent = words.values[first + 4u];
        int tangentY = int((tangent >> 16u) & 0x7fffu);
        if (tangentY >= 0x4000) tangentY -= 0x8000;
        compact.tangent = vec4(iridiumCompactDirection(vec2(
            unpackSnorm2x16(tangent & 0xffffu).x,
            clamp(float(tangentY) / 16383.0, -1.0, 1.0))),
            (tangent & 0x80000000u) != 0u ? -1.0 : 1.0);
        compact.uv0 = vec2(uintBitsToFloat(words.values[first + 5u]),
            uintBitsToFloat(words.values[first + 6u]));
        compact.color = unpackUnorm4x8(words.values[first + 7u]);
        compact.uv1 = unpackHalf2x16(words.values[first + 8u]);
        return compact;
    }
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
