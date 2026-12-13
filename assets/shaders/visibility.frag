#version 450

// M7.11b: the visibility raster's fragment stage: the payload only
// (include/visibility_payload.glsl). Compiled again with
// IRIDIUM_VISIBILITY_ALPHA_MASK for alpha-clipped materials, which evaluate
// the standard surface's opacity (base colour alpha only) and clip as the
// G-buffer does; opaque materials keep early depth testing.

#include "include/visibility_payload.glsl"

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragTexCoord0;
layout(location = 2) flat in uint fragPrimitive;
layout(location = 3) in vec2 fragTexCoord1;

layout(location = 0) out uvec2 outVisibility;

#if defined(IRIDIUM_VISIBILITY_ALPHA_MASK)
#extension GL_EXT_nonuniform_qualifier : require
#include "include/packed_material.glsl"

layout(std430, set = 1, binding = 0) readonly buffer MaterialTable {
    PackedMaterial materials[];
};
layout(set = 1, binding = 1) uniform texture2D materialTextureViews[];
layout(set = 2, binding = 0) uniform sampler materialSamplers[];

layout(push_constant) uniform CanonicalPushConstants {
    mat4 renderMatrix;
    uint materialIndex;
    uint padding0;
    uint padding1;
    uint padding2;
} push;

bool clipped() {
    PackedMaterial material = materials[push.materialIndex];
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
    outVisibility = iridiumPackVisibility(fragPrimitive, gl_FrontFacing, 0u,
        uint(gl_PrimitiveID));
}
