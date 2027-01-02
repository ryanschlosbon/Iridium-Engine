#pragma once

// M7.8: stratified points over a light's emitting area, for the shadow ground truth
// (--benchmark-light-samples). Harness only.
//
// The reference renders one hard shadow per frame with the light moved to one point of
// its area and averages the frames. Two shapes:
//   - a sun: the direction moves over the disc of the source's angular radius, uniform
//     in solid angle at the small angles suns have (uniform over the tangent-plane disc
//     of radius tan(angular radius));
//   - a sphere of radius R (spot and point lights): a Lambertian sphere looks like a
//     uniformly bright disc of radius R from every direction. Isotropic point emitters
//     placed in the ball with density 1 / sqrt(R^2 - r^2) project to a uniform disc
//     along every direction (the Abel inverse of a constant), so one position per frame
//     is right for every receiver at once. With r = R sin(t), t in [0, pi/2], the
//     radial density is sin^2(t).
// Point `index` of `count`: the radius (or t) is stratified by (index + 0.5) / count,
// the angles come from golden-ratio sequences.

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Iridium::LightAreaSampling {

    inline constexpr double Pi = 3.14159265358979323846;

    // A point in the unit disc, area-uniform (Fibonacci lattice).
    [[nodiscard]] inline glm::vec2 disc(uint32_t index, uint32_t count) noexcept {
        const double fraction = (static_cast<double>(index) + 0.5) /
            static_cast<double>((std::max)(count, 1u));
        const double angle = 2.0 * Pi *
            std::fmod(static_cast<double>(index) * 0.6180339887498949, 1.0);
        const double radius = std::sqrt(fraction);
        return { static_cast<float>(radius * std::cos(angle)),
            static_cast<float>(radius * std::sin(angle)) };
    }

    // A unit direction about +Z inside a cone of `angularRadius` radians: the sun's
    // direction for sample `index`, in the light's own frame.
    [[nodiscard]] inline glm::vec3 sunDirection(uint32_t index, uint32_t count,
        float angularRadius) noexcept {
        const glm::vec2 point = disc(index, count) * std::tan((std::max)(angularRadius, 0.0f));
        return glm::normalize(glm::vec3(point.x, point.y, 1.0f));
    }

    // An offset inside the unit ball whose projection along any direction is uniform
    // over the unit disc (see the header comment).
    [[nodiscard]] inline glm::vec3 sphereOffset(uint32_t index, uint32_t count) noexcept {
        const double fraction = (static_cast<double>(index) + 0.5) /
            static_cast<double>((std::max)(count, 1u));
        // Invert the cumulative of sin^2(t) on [0, pi/2]: (t - sin t cos t) / (pi / 2).
        double low = 0.0, high = 0.5 * Pi;
        for (int step = 0; step < 48; ++step) {
            const double middle = 0.5 * (low + high);
            const double cumulative = (middle - std::sin(middle) * std::cos(middle)) / (0.5 * Pi);
            (cumulative < fraction ? low : high) = middle;
        }
        const double radius = std::sin(0.5 * (low + high));
        // Direction uniform over the sphere from two golden-ratio sequences (R2).
        const double u = std::fmod(0.5 + static_cast<double>(index) * 0.7548776662466927, 1.0);
        const double v = std::fmod(0.5 + static_cast<double>(index) * 0.5698402909980532, 1.0);
        const double z = 1.0 - 2.0 * u;
        const double ring = std::sqrt((std::max)(0.0, 1.0 - z * z));
        const double azimuth = 2.0 * Pi * v;
        return { static_cast<float>(radius * ring * std::cos(azimuth)),
            static_cast<float>(radius * ring * std::sin(azimuth)),
            static_cast<float>(radius * z) };
    }

} // namespace Iridium::LightAreaSampling
