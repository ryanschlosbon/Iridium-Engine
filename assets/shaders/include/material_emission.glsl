#ifndef IRIDIUM_MATERIAL_EMISSION_GLSL
#define IRIDIUM_MATERIAL_EMISSION_GLSL

// M9d D4: a material's emission in scene-linear ACEScg, shared by the standard
// surface, the complex material and the reflection-probe capture. The CPU twin is
// evaluateMaterialSurface (src/material/MaterialCompiler.cpp); keep the two in step.
//
// Requires scene_color.glsl and packed_material.glsl.
//
// `emissiveTexel` is the emissive texture's value, or vec3(1) without one.
//
//   Authored emission: the Rec.709 factor times the texel, converted to ACEScg. With
//   a texture stored in ACEScg (bit 21) the factor is converted and the texel is not.
//
//   Temperature emission (bit 23, src/material/MaterialEmission.h): the factor is
//   already a blackbody colour in ACEScg and the texture is a mask. Its luminance
//   scales the emission and its hue is ignored, so the temperature sets the colour.
bool packedMaterialEmissionIsTemperature(PackedMaterial material) {
    return (material.featureFlags & (1u << 23u)) != 0u;
}

vec3 packedMaterialEmission(PackedMaterial material, vec3 emissiveTexel) {
    vec3 emissive = material.emissiveFactorStrength.rgb *
        material.emissiveFactorStrength.a;
    if (packedMaterialEmissionIsTemperature(material)) {
        vec3 mask = packedMaterialEmissiveIsAcesCg(material)
            ? emissiveTexel : linearSrgbToAcesCg(emissiveTexel);
        return emissive *
            dot(mask, vec3(0.2722287168, 0.6740817658, 0.0536895174));
    }
    return packedMaterialEmissiveIsAcesCg(material)
        ? linearSrgbToAcesCg(emissive) * emissiveTexel
        : linearSrgbToAcesCg(emissive * emissiveTexel);
}

#endif
