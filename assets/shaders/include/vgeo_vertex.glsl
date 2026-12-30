#ifndef IRIDIUM_VGEO_VERTEX_GLSL
#define IRIDIUM_VGEO_VERTEX_GLSL

// M8b.3 (ADR-0021): a cluster's own vertices, read from its page through the
// primitive's cluster data (renderer/rhi/GeometryClusters.h,
// GeometryClusterVertex). Requires GL_EXT_buffer_reference. A vertex is named
// by the 32-bit word it starts at, counted from the start of the primitive's
// cluster data; the visibility payload carries that name for cluster draws.
//
// Ten words: position (3 floats), octahedral normal, octahedral tangent with
// the handedness in bit 31, uv0 (2 floats), colour (unorm8 x4), uv1 (2 floats).
// Include gpu_scene_geometry_access.glsl first for the full-vertex fetch.

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer
    VgeoWords { uint values[]; };

const uint VgeoVertexWords = 10u;

vec3 vgeoVertexPosition(VgeoWords words, uint word) {
    return vec3(uintBitsToFloat(words.values[word]),
        uintBitsToFloat(words.values[word + 1u]),
        uintBitsToFloat(words.values[word + 2u]));
}

vec3 vgeoUnfoldOctahedral(vec2 e) {
    vec3 v = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) {
        v.xy = (1.0 - abs(v.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(v.xy, vec2(0.0)));
    }
    return normalize(v);
}

#ifdef IRIDIUM_GPU_SCENE_GEOMETRY_ACCESS_GLSL
IridiumVertex vgeoFetchVertex(VgeoWords words, uint word) {
    IridiumVertex result;
    result.position = vgeoVertexPosition(words, word);
    uint normal = words.values[word + 3u];
    result.normal = vgeoUnfoldOctahedral(vec2(float(int(normal << 16u) >> 16),
        float(int(normal) >> 16)) / 32767.0);
    uint tangent = words.values[word + 4u];
    result.tangent = vec4(vgeoUnfoldOctahedral(vec2(
            float(int(tangent << 16u) >> 16) / 32767.0,
            float(int(tangent << 1u) >> 17) / 16383.0)),
        (tangent & 0x80000000u) != 0u ? -1.0 : 1.0);
    result.uv0 = vec2(uintBitsToFloat(words.values[word + 5u]),
        uintBitsToFloat(words.values[word + 6u]));
    result.color = unpackUnorm4x8(words.values[word + 7u]);
    result.uv1 = vec2(uintBitsToFloat(words.values[word + 8u]),
        uintBitsToFloat(words.values[word + 9u]));
    return result;
}
#endif

#endif
