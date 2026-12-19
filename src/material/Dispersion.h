#pragma once

#include "material/DispersionWeightData.h"
#include "renderer/color/Spectral.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

// M9d D6: raster dispersion. The CPU twin of assets/shaders/include/dispersion.glsl;
// keep the two in step.
//
// Glass bends short wavelengths more than long ones. glTF KHR_materials_dispersion
// stores dispersion = 20 / V, with V the Abbe number, and defines the index at a
// wavelength by the first two Cauchy terms through the d, F and C lines:
//
//     n(lambda) = max(n_d + (n_d - 1) / V * (523655 / lambda^2 - 1.5168), 1)
//
// (lambda in nanometres; n_d is the material's index of refraction).
//
// A pixel of dispersive glass looks through the glass at `count` wavelengths spread
// evenly over the spectrum and shifted by a per-pixel offset. Lookup i is weighted by
// the colour its wavelength contributes (the eye's response under D65 in ACEScg, as a
// density whose integral is white), so over the offset the weights of a set sum to
// white. The shader combines them as
//
//     centre + sum_i weight_i * (lookup_i - centre)
//
// with `centre` the lookup at n_d. That has the same expectation as the plain
// weighted sum and is exact wherever every wavelength sees the same thing, so glass
// over a uniform background stays neutral with any sample count.
namespace Iridium {

    inline constexpr int DispersionMaximumSamples = 64;
    // The sample counts used when the project does not say: with temporal jitter
    // (the temporal resolve averages frames) and without it (a fixed pattern).
    // Eight is the smallest count within 1% of a 64-wavelength reference, still and
    // moving, in both glass paths (docs/milestones/M9d-colour-fidelity.md, D6).
    inline constexpr int DispersionDefaultSamples = 8;
    inline constexpr int DispersionDefaultStaticSamples = 8;

    [[nodiscard]] inline float dispersionIor(float ior, float dispersion,
        float wavelengthNm) noexcept {
        const float spread = (ior - 1.0f) * dispersion * 0.05f;
        return (std::max)(ior + spread *
            (523655.0f / (wavelengthNm * wavelengthNm) - 1.5168f), 1.0f);
    }

    [[nodiscard]] inline float dispersionWavelength(int index, int count,
        float offset) noexcept {
        return DispersionData::FirstNm + (static_cast<float>(index) + offset) /
            static_cast<float>(count) * (DispersionData::LastNm - DispersionData::FirstNm);
    }

    [[nodiscard]] inline glm::vec3 dispersionWeight(float wavelengthNm, int count,
        Color::StandardObserver observer) noexcept {
        const auto& table = observer == Color::StandardObserver::Cie2015TwoDegree
            ? DispersionData::Cie2015 : DispersionData::Cie1931;
        const float position = std::clamp((wavelengthNm - DispersionData::FirstNm) /
            DispersionData::StepNm, 0.0f, static_cast<float>(DispersionData::KnotCount - 1));
        const int knot = (std::min)(static_cast<int>(position), DispersionData::KnotCount - 2);
        const float blend = position - static_cast<float>(knot);
        const auto& low = table[static_cast<std::size_t>(knot)];
        const auto& high = table[static_cast<std::size_t>(knot) + 1u];
        const glm::vec3 density = glm::mix(glm::vec3(low[0], low[1], low[2]),
            glm::vec3(high[0], high[1], high[2]), blend);
        return density * ((DispersionData::LastNm - DispersionData::FirstNm) /
            static_cast<float>(count));
    }

    [[nodiscard]] inline float dispersionOffset(const glm::vec2& pixel,
        uint32_t sequenceIndex, bool jitterActive) noexcept {
        if (!jitterActive) return 0.5f;
        const glm::vec2 cell = glm::floor(pixel);
        const float noise = glm::fract(52.9829189f *
            glm::fract(glm::dot(cell, glm::vec2(0.06711056f, 0.00583715f))));
        return glm::fract(noise + static_cast<float>(sequenceIndex & 1023u) * 0.61803399f);
    }

}
