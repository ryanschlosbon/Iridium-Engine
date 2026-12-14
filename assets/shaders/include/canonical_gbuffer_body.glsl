#include "include/scene_color.glsl"
#include "include/packed_material.glsl"
#include "include/material_normal.glsl"
#define IRIDIUM_MOTION_FRAGMENT 1
#include "include/motion_vectors.glsl"

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragTexCoord0;
layout(location = 2) in vec3 fragNormal;
layout(location = 3) in vec3 fragWorldPos;
layout(location = 4) in vec4 fragTangent;
layout(location = 5) in vec2 fragTexCoord1;

#if defined(IRIDIUM_INDEXED_MATERIAL_TEXTURES)
#extension GL_EXT_nonuniform_qualifier : require
layout(std430, set = 1, binding = 0) readonly buffer MaterialTable {
    PackedMaterial materials[];
};
layout(set = 1, binding = 1) uniform texture2D materialTextureViews[];
layout(set = 2, binding = 0) uniform sampler materialSamplers[];
#else
layout(set = 1, binding = 0) uniform sampler2D baseColorMap;
layout(set = 1, binding = 1) uniform sampler2D metallicRoughnessMap;
layout(set = 1, binding = 2) uniform sampler2D normalMap;
layout(set = 1, binding = 3) uniform sampler2D occlusionMap;
layout(set = 1, binding = 4) uniform sampler2D emissiveMap;
layout(set = 1, binding = 5) uniform sampler2D diffuseMap;
layout(set = 1, binding = 6) uniform sampler2D specularGlossinessMap;
layout(set = 1, binding = 12) uniform sampler2D specularMap;
layout(set = 1, binding = 13) uniform sampler2D specularColorMap;
layout(set = 1, binding = 17) uniform sampler2D transmissionMap;
layout(std430, set = 1, binding = 21) readonly buffer MaterialTable {
    PackedMaterial materials[];
};
#endif

layout(push_constant) uniform CanonicalPushConstants {
    mat4 renderMatrix;
    uint materialIndex;
    uint padding0;
    uint padding1;
    uint padding2;
} push;

vec4 sampleMaterialTexture(PackedMaterial material, uint semantic) {
    vec2 uv = packedMaterialUv(material, semantic,
        fragTexCoord0, fragTexCoord1);
#if defined(IRIDIUM_INDEXED_MATERIAL_TEXTURES)
    uint viewIndex = material.textureIndices[semantic];
    uint samplerIndex = packedMaterialSamplerIndex(material, semantic);
    return texture(sampler2D(
        materialTextureViews[nonuniformEXT(viewIndex)],
        materialSamplers[nonuniformEXT(samplerIndex)]), uv);
#else
    if (semantic == 0u) return texture(baseColorMap, uv);
    if (semantic == 1u) return texture(metallicRoughnessMap, uv);
    if (semantic == 2u) return texture(normalMap, uv);
    if (semantic == 3u) return texture(occlusionMap, uv);
    if (semantic == 4u) return texture(emissiveMap, uv);
    if (semantic == 5u) return texture(diffuseMap, uv);
    if (semantic == 6u) return texture(specularGlossinessMap, uv);
    if (semantic == 12u) return texture(specularMap, uv);
    if (semantic == 13u) return texture(specularColorMap, uv);
    if (semantic == 17u) return texture(transmissionMap, uv);
    return vec4(1.0);
#endif
}

#define IRIDIUM_SURFACE_ALPHA_CLIP 1
#include "include/canonical_surface.glsl"
#include "include/canonical_gbuffer_outputs.glsl"

void main() {
    PackedMaterial material = materials[push.materialIndex];
    if (material.schemaVersion != MATERIAL_SCHEMA_VERSION) discard;
    CanonicalSurface surface = canonicalEvaluateSurface(material, fragColor,
        fragNormal, fragTangent, gl_FrontFacing);
    canonicalWriteGBuffer(surface, material, push.materialIndex,
        iridiumMotionVector());
}
