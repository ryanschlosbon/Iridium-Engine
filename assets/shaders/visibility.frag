#version 450
#extension GL_EXT_fragment_shader_barycentric : require

// M7.11b: the visibility raster's fragment stage: the payload only
// (include/visibility_payload.glsl). M7.11d: the triangle is named by its
// three vertex indices, read per vertex (VK_KHR_fragment_shader_barycentric);
// gl_PrimitiveID cost the raster 3 ms of 5.3 on the 256-instance stress. Compiled again with
// IRIDIUM_VISIBILITY_ALPHA_MASK for alpha-clipped materials, which evaluate
// the standard surface's opacity (base colour alpha only) and clip as the
// G-buffer does; opaque materials keep early depth testing.

#include "include/visibility_payload.glsl"

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragTexCoord0;
layout(location = 2) flat in uint fragPrimitive;
layout(location = 3) in vec2 fragTexCoord1;
layout(location = 4) pervertexEXT in uint fragVertexIndex[];

layout(location = 0) out uvec4 outVisibility;

#if defined(IRIDIUM_VISIBILITY_ALPHA_MASK)
#extension GL_EXT_nonuniform_qualifier : require
#include "include/packed_material.glsl"

layout(std430, set = 1, binding = 0) readonly buffer MaterialTable {
    PackedMaterial materials[];
};
layout(set = 1, binding = 1) uniform texture2D materialTextureViews[];
layout(set = 2, binding = 0) uniform sampler materialSamplers[];

#if defined(IRIDIUM_VISIBILITY_MATERIAL_FROM_PRIMITIVE)
// M8.3: cluster draws mix materials in one draw, so the material comes from
// the primitive record (as the resolve reads it) instead of a push constant.
#include "include/gpu_scene_records.glsl"
// M8b.3: cluster draws carry the payload's cluster-vertices bit in fragPrimitive.
uint clipMaterialIndex() {
    return primitives.values[fragPrimitive & ~IRIDIUM_VISIBILITY_CLUSTER_VERTICES]
        .binding.z & 0x000fffffu;
}
#else
layout(push_constant) uniform CanonicalPushConstants {
    mat4 renderMatrix;
    uint materialIndex;
    uint padding0;
    uint padding1;
    uint padding2;
} push;
uint clipMaterialIndex() { return push.materialIndex; }
#endif

bool clipped() {
    PackedMaterial material = materials[clipMaterialIndex()];
    vec4 baseSample = vec4(1.0);
    if (packedMaterialHasTexture(material, MATERIAL_TEXTURE_BASE_COLOR)) {
        vec2 uv = packedMaterialUv(material, MATERIAL_TEXTURE_BASE_COLOR,
            fragTexCoord0, fragTexCoord1);
        uint viewIndex = material.textureIndices[MATERIAL_TEXTURE_BASE_COLOR];
        uint samplerIndex = packedMaterialSamplerIndex(material,
            MATERIAL_TEXTURE_BASE_COLOR);
        baseSample = texture(sampler2D(
            materialTextureViews[nonuniformEXT(viewIndex)],
            materialSamplers[nonuniformEXT(samplerIndex)]), uv);
    }
    // canonicalSurfaceAlpha / canonicalSurfaceClipped (canonical_surface.glsl).
    float alpha = baseSample.a * material.baseColorFactor.a * fragColor.a;
    return material.alphaMode == 1u && alpha < material.surfaceParameters.y;
}
#endif

void main() {
#if defined(IRIDIUM_VISIBILITY_ALPHA_MASK)
    if (clipped()) discard;
#endif
    outVisibility = iridiumPackVisibility(fragPrimitive, gl_FrontFacing,
        uvec3(fragVertexIndex[0], fragVertexIndex[1], fragVertexIndex[2]));
}
