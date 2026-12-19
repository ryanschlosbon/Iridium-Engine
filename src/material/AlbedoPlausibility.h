#pragma once

// M9d D3: the albedo check (RenderDebugView::AlbedoPlausibility). The CPU twin of
// assets/shaders/include/albedo_plausibility.glsl; keep the two in step.
//
// It flags surface colours no real material has. The limits are the base colour
// ranges of "The PBR Guide, Part 2" (Allegorithmic / Adobe Substance 3D), which gives
// them as sRGB code values derived from measured data:
//   - non-metal: not darker than 30 sRGB (tolerant) or 50 sRGB (strict), and not
//     brighter than 240 sRGB;
//   - raw metal: reflectance of 70 to 100%, which is 180 to 255 sRGB.
// They are decoded to linear here and tested on luminance, so a saturated colour is
// not flagged for its dark channels and the test does not depend on the colour space.
// Dirty or oxidised metal legitimately reflects less; the metal flag is a prompt to
// check, not an error.

#include <glm/glm.hpp>

namespace Iridium {

    inline constexpr float kAlbedoDarkLimit = 0.012983f;          // 30 sRGB
    inline constexpr float kAlbedoDarkStrictLimit = 0.031896f;    // 50 sRGB
    inline constexpr float kAlbedoBrightLimit = 0.871367f;        // 240 sRGB
    inline constexpr float kMetalReflectanceLimit = 0.456411f;    // 180 sRGB
    // Above this normal-incidence reflectance a surface is taken as metal when only
    // the canonical G-buffer is known. Dielectrics stay below about 0.17 (diamond).
    inline constexpr float kMetalF0Threshold = 0.2f;
    // Luminance weights of ACEScg (the Y row of the AP1 primary matrix).
    inline constexpr glm::vec3 kAcesCgLuminanceWeights{ 0.2722287168f, 0.6740817658f,
        0.0536895174f };

    enum class AlbedoPlausibility : uint8_t {
        InRange,
        TooDark,          // darker than the tolerant limit
        DarkerThanStrict, // between the tolerant and the strict limit
        TooBright,
        MetalTooDark,
    };

    [[nodiscard]] inline float acesCgLuminance(glm::vec3 acesCg) noexcept {
        return glm::dot(acesCg, kAcesCgLuminanceWeights);
    }

    [[nodiscard]] constexpr AlbedoPlausibility classifyAlbedo(float albedoLuminance,
        float reflectanceLuminance, bool metal) noexcept {
        if (metal) {
            return reflectanceLuminance < kMetalReflectanceLimit
                ? AlbedoPlausibility::MetalTooDark : AlbedoPlausibility::InRange;
        }
        if (albedoLuminance < kAlbedoDarkLimit) return AlbedoPlausibility::TooDark;
        if (albedoLuminance < kAlbedoDarkStrictLimit) return AlbedoPlausibility::DarkerThanStrict;
        if (albedoLuminance > kAlbedoBrightLimit) return AlbedoPlausibility::TooBright;
        return AlbedoPlausibility::InRange;
    }

    // The debug view's colour: grey luminance in range, otherwise a flag colour.
    [[nodiscard]] inline glm::vec3 albedoPlausibilityColor(float albedoLuminance,
        float reflectanceLuminance, bool metal) noexcept {
        switch (classifyAlbedo(albedoLuminance, reflectanceLuminance, metal)) {
        case AlbedoPlausibility::TooDark: return { 0.0f, 0.1f, 1.0f };
        case AlbedoPlausibility::DarkerThanStrict: return { 0.0f, 0.25f, 0.3f };
        case AlbedoPlausibility::TooBright: return { 1.0f, 0.0f, 0.0f };
        case AlbedoPlausibility::MetalTooDark: return { 1.0f, 0.45f, 0.0f };
        case AlbedoPlausibility::InRange: break;
        }
        return glm::vec3(metal ? reflectanceLuminance : albedoLuminance);
    }

    // From the canonical G-buffer (diffuse albedo and RGB F0, no metalness).
    [[nodiscard]] inline glm::vec3 albedoPlausibilityFromGBuffer(glm::vec3 diffuse,
        glm::vec3 f0) noexcept {
        const float reflectance = acesCgLuminance(f0);
        return albedoPlausibilityColor(acesCgLuminance(diffuse), reflectance,
            reflectance > kMetalF0Threshold);
    }

    // From a material that knows its base colour and metalness.
    [[nodiscard]] inline glm::vec3 albedoPlausibilityFromMaterial(glm::vec3 baseColor,
        float metallic) noexcept {
        const float luminance = acesCgLuminance(baseColor);
        return albedoPlausibilityColor(luminance, luminance, metallic > 0.5f);
    }

} // namespace Iridium
