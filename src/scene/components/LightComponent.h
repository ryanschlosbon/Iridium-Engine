#pragma once
#include <cmath>
#include <cstdint>

#include <glm/glm.hpp>

enum class LightType {
    Directional = 0, // Sun
    Point = 1,       // Light bulb
    Spot = 2,        // Flashlight / Street lamp
    Area = 3         // Readable legacy value; strict M5 cook rejects it.
};

enum class LightShadowQuality {
    Low = 0,
    Medium = 1,
    High = 2,
    Ultra = 3,
};

// M9d D4 (schema 3): what gives the light its colour. Only the colour changes:
// the photometric intensity is the same number in both modes.
enum class LightColorMode {
    Rgb = 0,          // colorLinearRec709
    Temperature = 1,  // a blackbody at colorTemperatureKelvin, with colorTintDuv
};

struct LightComponent {
    static constexpr float MinimumColorTemperatureKelvin = 1'000.0f;
    static constexpr float MaximumColorTemperatureKelvin = 40'000.0f;
    static constexpr float MaximumColorTintDuv = 0.05f;

    // The one rule for the three colour fields, used by the source validator, the
    // cooked decoder and light extraction.
    [[nodiscard]] static bool validColorSettings(int32_t mode, float kelvin,
        float duv) noexcept {
        return mode >= 0 && mode <= 1 && std::isfinite(kelvin) &&
            kelvin >= MinimumColorTemperatureKelvin &&
            kelvin <= MaximumColorTemperatureKelvin &&
            std::isfinite(duv) && std::abs(duv) <= MaximumColorTintDuv;
    }

    LightType type = LightType::Directional;

    // Canonical persisted chromaticity. The editor presents an sRGB picker but
    // converts to/from this nonnegative linear Rec.709/D65 value.
    glm::vec3 colorLinearRec709{ 1.0f };

    // Both colours persist, so switching the mode loses neither. In Temperature
    // mode the colour is computed from Planck's law straight into the scene colour
    // space (renderer/lighting/LightColor.h), so warm lights that Rec.709 cannot
    // hold keep their colour. The tint is a Duv offset from the Planckian locus:
    // positive is greener, negative more magenta.
    LightColorMode colorMode = LightColorMode::Rgb;
    float colorTemperatureKelvin = 6'500.0f;
    float colorTintDuv = 0.0f;

    // Physical intensity fields remain separate so changing the light type never
    // silently changes units. Only the field appropriate to type is shaded.
    // Practical creation defaults: clear-day sun and a useful local fixture.
    // Persisted values remain physical lux/candela and existing scenes retain
    // their explicitly authored values.
    float illuminanceLux = 100'000.0f;
    float luminousIntensityCandela = 10'000.0f;

    float rangeMeters = 10.0f;
    float sourceRadiusMeters = 0.05f;
    float innerConeDegrees = 12.5f;
    float outerConeDegrees = 45.0f;
    bool castsShadows = true;
    LightShadowQuality shadowQuality = LightShadowQuality::High;
    int32_t priority = 0;
};
