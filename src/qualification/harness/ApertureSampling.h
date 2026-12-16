#pragma once

// M9c C8: stratified points over a lens aperture, for the depth-of-field ground truth
// (--benchmark-aperture-samples). Harness only.
//
// The aperture is the shape depth_of_field_gather.comp gives a bokeh: a regular polygon of
// `blades` sides with circumradius 1 and a vertex at the top (+y) before rotation,
// rounded toward the circle by `curvature`; fewer than 3 blades is the unit circle.
// Point i of n is area-uniform: (i + 0.5) / n picks the radius as sqrt of the area
// fraction, and the golden-ratio sequence picks the angle through the inverse of the
// cumulative r(theta)^2 (the Fibonacci lattice mapped onto the shape).

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace Iridium::ApertureSampling {

    inline constexpr float Pi = 3.14159265358979f;

    // The aperture's radius along an angle (from +x, y up), at unit circumradius.
    [[nodiscard]] inline float radius(float angle, int32_t blades, float curvature,
        float rotationRadians) noexcept {
        if (blades < 3) return 1.0f;
        const float sector = 2.0f * Pi / static_cast<float>(blades);
        const float a = angle - rotationRadians - 0.5f * Pi;
        const float t = a - sector * std::floor(a / sector) - 0.5f * sector;
        const float polygon = std::cos(0.5f * sector) / std::cos(t);
        const float c = std::clamp(curvature, 0.0f, 1.0f);
        return polygon * (1.0f - c) + c;
    }

    // Point `index` of `count` over the aperture (y up), at unit circumradius.
    [[nodiscard]] inline glm::vec2 point(uint32_t index, uint32_t count, int32_t blades,
        float curvature, float rotationRadians) noexcept {
        constexpr int Bins = 2048;
        const float areaFraction = (static_cast<float>(index) + 0.5f) /
            static_cast<float>((std::max)(count, 1u));
        const double golden = 0.6180339887498949;
        const double angular = std::fmod(static_cast<double>(index) * golden, 1.0);
        // Invert the cumulative r^2 over the turn (the area each angle sweeps).
        std::array<double, Bins + 1> cumulative{};
        for (int bin = 0; bin < Bins; ++bin) {
            const float angle = (static_cast<float>(bin) + 0.5f) * (2.0f * Pi / Bins);
            const double r = radius(angle, blades, curvature, rotationRadians);
            cumulative[bin + 1] = cumulative[bin] + r * r;
        }
        const double target = angular * cumulative[Bins];
        int bin = 0;
        while (bin < Bins - 1 && cumulative[bin + 1] < target) ++bin;
        const double width = cumulative[bin + 1] - cumulative[bin];
        const double within = width > 0.0 ? (target - cumulative[bin]) / width : 0.5;
        const float angle = static_cast<float>((bin + within) * (2.0 * Pi / Bins));
        const float r = radius(angle, blades, curvature, rotationRadians) *
            std::sqrt(areaFraction);
        return { r * std::cos(angle), r * std::sin(angle) };
    }

} // namespace Iridium::ApertureSampling
