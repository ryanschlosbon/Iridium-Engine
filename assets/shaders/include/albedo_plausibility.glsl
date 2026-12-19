#ifndef IRIDIUM_ALBEDO_PLAUSIBILITY_GLSL
#define IRIDIUM_ALBEDO_PLAUSIBILITY_GLSL

// M9d D3: the albedo check debug view (RenderDebugView 27). The CPU twin, with the
// source of the limits, is src/material/AlbedoPlausibility.h; keep the two in step.
//
// Limits are linear luminance (the sRGB code values of the Substance PBR Guide,
// part 2, decoded): a non-metal's base colour is not darker than 30 sRGB (50 for the
// strict limit) and not brighter than 240 sRGB; raw metal reflects at least 180 sRGB.
const float IRIDIUM_ALBEDO_DARK_LIMIT = 0.012983;
const float IRIDIUM_ALBEDO_DARK_STRICT_LIMIT = 0.031896;
const float IRIDIUM_ALBEDO_BRIGHT_LIMIT = 0.871367;
const float IRIDIUM_METAL_REFLECTANCE_LIMIT = 0.456411;
// Above this normal-incidence reflectance a surface is treated as metal when only
// the canonical G-buffer is known (dielectrics stay below about 0.17, diamond).
const float IRIDIUM_METAL_F0_THRESHOLD = 0.2;

float iridiumAcesCgLuminance(vec3 acesCg) {
    return dot(acesCg, vec3(0.2722287168, 0.6740817658, 0.0536895174));
}

// In range: the luminance as grey, so the surface stays readable. Out of range:
// blue (non-metal too dark), dim cyan (darker than the strict limit only), red
// (non-metal too bright), orange (metal reflectance too low for raw metal).
vec3 iridiumAlbedoPlausibilityColor(float albedoLuminance, float reflectanceLuminance,
    bool metal) {
    if (metal) {
        return reflectanceLuminance < IRIDIUM_METAL_REFLECTANCE_LIMIT
            ? vec3(1.0, 0.45, 0.0) : vec3(reflectanceLuminance);
    }
    if (albedoLuminance < IRIDIUM_ALBEDO_DARK_LIMIT) return vec3(0.0, 0.1, 1.0);
    if (albedoLuminance < IRIDIUM_ALBEDO_DARK_STRICT_LIMIT) return vec3(0.0, 0.25, 0.3);
    if (albedoLuminance > IRIDIUM_ALBEDO_BRIGHT_LIMIT) return vec3(1.0, 0.0, 0.0);
    return vec3(albedoLuminance);
}

// From the canonical G-buffer, which stores diffuse albedo and RGB F0 and no
// metalness: a high F0 means metal, whose base colour is its F0.
vec3 iridiumAlbedoPlausibilityFromGBuffer(vec3 diffuse, vec3 f0) {
    float reflectance = iridiumAcesCgLuminance(f0);
    return iridiumAlbedoPlausibilityColor(iridiumAcesCgLuminance(diffuse), reflectance,
        reflectance > IRIDIUM_METAL_F0_THRESHOLD);
}

// From a material that knows its base colour and metalness.
vec3 iridiumAlbedoPlausibilityFromMaterial(vec3 baseColor, float metallic) {
    float luminance = iridiumAcesCgLuminance(baseColor);
    return iridiumAlbedoPlausibilityColor(luminance, luminance, metallic > 0.5);
}

#endif
