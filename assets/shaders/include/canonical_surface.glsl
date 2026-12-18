#ifndef IRIDIUM_CANONICAL_SURFACE_GLSL
#define IRIDIUM_CANONICAL_SURFACE_GLSL

// M7.11b: the standard (closure class StandardDeferred) surface evaluation,
// shared by the G-buffer fragment shader and the visibility resolve. It was
// factored out of canonical_gbuffer_body.glsl unchanged.
//
// Requires scene_color.glsl, packed_material.glsl and material_normal.glsl,
// and a definition before this include of
//   vec4 sampleMaterialTexture(PackedMaterial material, uint semantic);
// (implicit derivatives in the G-buffer, analytic gradients in the resolve).
// With IRIDIUM_SURFACE_ALPHA_CLIP the evaluation discards alpha-clipped
// fragments where the G-buffer always did; the resolve leaves clipping to the
// visibility raster.

struct CanonicalSurface {
    vec3 normal;
    float f90;
    vec3 diffuse;
    float ao;
    vec3 emissive;      // ACEScg
    vec3 f0;
    float roughness;
};

vec4 sampleOrOne(PackedMaterial material, uint semantic) {
    return packedMaterialHasTexture(material, semantic)
        ? sampleMaterialTexture(material, semantic) : vec4(1.0);
}

float canonicalSurfaceAlpha(PackedMaterial material, vec4 baseSample, vec4 vertexColor) {
    return baseSample.a * material.baseColorFactor.a * vertexColor.a;
}

bool canonicalSurfaceClipped(PackedMaterial material, float alpha) {
    return material.alphaMode == 1u && alpha < material.surfaceParameters.y;
}

CanonicalSurface canonicalEvaluateSurface(PackedMaterial material, vec4 vertexColor,
    vec3 vertexNormal, vec4 vertexTangent, bool frontFacing) {
    vec4 baseSample = sampleOrOne(material, MATERIAL_TEXTURE_BASE_COLOR);
#if defined(IRIDIUM_SURFACE_ALPHA_CLIP)
    float alpha = canonicalSurfaceAlpha(material, baseSample, vertexColor);
    if (canonicalSurfaceClipped(material, alpha)) discard;
#endif
    vec3 baseColor = packedMaterialBaseColorIsAcesCg(material)
        ? baseSample.rgb * linearSrgbToAcesCg(
            material.baseColorFactor.rgb * vertexColor.rgb)
        : linearSrgbToAcesCg(baseSample.rgb *
            material.baseColorFactor.rgb * vertexColor.rgb);

    vec4 mrSample = sampleOrOne(
        material, MATERIAL_TEXTURE_METALLIC_ROUGHNESS);
    float roughness = clamp(mrSample.g *
        material.metallicRoughnessIorSpecular.y, 0.0, 1.0);
    float metallic = clamp(mrSample.b *
        material.metallicRoughnessIorSpecular.x, 0.0, 1.0);
    float ior = max(material.metallicRoughnessIorSpecular.z, 1.0);
    float specularWeight = material.metallicRoughnessIorSpecular.w *
        sampleOrOne(material, 12u).a;
    vec3 specularColor = material.specularColorNormalScale.rgb *
        sampleOrOne(material, 13u).rgb;
    float dielectricScalar = pow((ior - 1.0) / (ior + 1.0), 2.0);
    vec3 dielectricF0 = linearSrgbToAcesCg(
        dielectricScalar * specularColor) * specularWeight;
    vec3 f0 = mix(dielectricF0, baseColor, metallic);
    float f90 = mix(specularWeight, 1.0, metallic);
    vec3 diffuse = baseColor * (1.0 - metallic);

    if (material.workflow == 1u) {
        vec4 diffuseSample = sampleOrOne(material, 5u);
        vec4 specGlossSample = sampleOrOne(material, 6u);
        diffuse = packedMaterialDiffuseIsAcesCg(material)
            ? diffuseSample.rgb * linearSrgbToAcesCg(
                material.diffuseFactor.rgb * vertexColor.rgb)
            : linearSrgbToAcesCg(diffuseSample.rgb *
                material.diffuseFactor.rgb * vertexColor.rgb);
        f0 = linearSrgbToAcesCg(specGlossSample.rgb *
            material.specularGlossinessFactorGloss.rgb);
        f90 = 1.0;
        roughness = 1.0 - material.specularGlossinessFactorGloss.a *
            specGlossSample.a;
    }

    float handedness = abs(vertexTangent.w) < 0.001 ? 1.0 : vertexTangent.w;
    MaterialTangentFrame frame = materialBuildTangentFrame(vertexNormal,
        vertexTangent.xyz, handedness, material.doubleSided != 0u, frontFacing);
    if (packedMaterialHasTexture(material, MATERIAL_TEXTURE_NORMAL)) {
        vec3 encodedNormal = sampleMaterialTexture(
            material, MATERIAL_TEXTURE_NORMAL).rgb;
        if (packedMaterialReconstructNormalZ(
            material, MATERIAL_TEXTURE_NORMAL))
            encodedNormal =
                materialReconstructEncodedNormalZ(
                    encodedNormal);
        frame.normal = materialApplyTangentNormal(frame,
            encodedNormal,
            packedMaterialScalar(material, MATERIAL_TEXTURE_NORMAL));
    }

    float ao = 1.0;
    if (packedMaterialHasTexture(material, MATERIAL_TEXTURE_OCCLUSION)) {
        float sampledAo = sampleMaterialTexture(
            material, MATERIAL_TEXTURE_OCCLUSION).r;
        ao = mix(1.0, sampledAo,
            packedMaterialScalar(material, MATERIAL_TEXTURE_OCCLUSION));
    }

    // The factor is Rec.709. A texel of 1 (no texture) multiplies exactly, so the
    // default branch is the conversion every material has always had.
    vec3 emissive = material.emissiveFactorStrength.rgb *
        material.emissiveFactorStrength.a;
    vec3 emissiveTexel = vec3(1.0);
    if (packedMaterialHasTexture(material, MATERIAL_TEXTURE_EMISSIVE))
        emissiveTexel = sampleMaterialTexture(
            material, MATERIAL_TEXTURE_EMISSIVE).rgb;
    emissive = packedMaterialEmissiveIsAcesCg(material)
        ? linearSrgbToAcesCg(emissive) * emissiveTexel
        : linearSrgbToAcesCg(emissive * emissiveTexel);

    CanonicalSurface surface;
    surface.normal = frame.normal;
    surface.f90 = f90;
    surface.diffuse = diffuse;
    surface.ao = ao;
    surface.emissive = emissive;
    surface.f0 = f0;
    surface.roughness = roughness;
    return surface;
}

#endif
