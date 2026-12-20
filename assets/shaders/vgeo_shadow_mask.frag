#version 450
#extension GL_EXT_nonuniform_qualifier : require

// M8.7: alpha clipping for cluster casters (depth only). The opacity is the
// standard surface's (base colour alpha only), as the indexed shadow mask
// stages and visibility.frag evaluate it; the material comes from the
// primitive record because one draw mixes materials.

#include "include/packed_material.glsl"
#include "include/gpu_scene_records.glsl"

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec2 fragTexCoord0;
layout(location = 2) flat in uint fragPrimitive;
layout(location = 3) in vec2 fragTexCoord1;

layout(std430, set = 1, binding = 0) readonly buffer MaterialTable {
    PackedMaterial materials[];
};
layout(set = 1, binding = 1) uniform texture2D materialTextureViews[];
layout(set = 2, binding = 0) uniform sampler materialSamplers[];

void main() {
    PackedMaterial material =
        materials[primitives.values[fragPrimitive].binding.z & 0x000fffffu];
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
    float alpha = baseSample.a * material.baseColorFactor.a * fragColor.a;
    if (material.alphaMode == 1u && alpha < material.surfaceParameters.y) discard;
}
