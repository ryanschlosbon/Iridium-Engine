#pragma once

#include "renderer/rhi/ShadowSettings.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Iridium {

    // Backend-neutral physical result used by conventional maps now and by
    // virtual/RT shadow representations later. Radii are deliberately split:
    // the blocker search is an input-footprint bound, while the filter radius
    // is the measured penumbra at the receiver.
    struct ShadowContactFilterPlan {
        float blockerSearchRadiusTexels = 0.0f;
        float penumbraRadiusTexels = 0.0f;
        uint32_t blockerSearchSamples = 0;
        uint32_t filterSamples = 1;
        bool contactHardening = false;
    };

    [[nodiscard]] inline ShadowContactFilterPlan directionalShadowFilterPlan(
        float receiverDepth, float averageBlockerDepth,
        float shadowDepthSpanMeters, float worldUnitsPerTexel,
        float sourceAngularDiameterDegrees, ShadowFilterProfile profile,
        float projectMaximumPenumbraTexels) noexcept {
        ShadowContactFilterPlan result{
            .filterSamples = profile.filterSamples,
        };
        if (!profile.contactHardening || profile.blockerSearchSamples == 0 ||
            !(receiverDepth > averageBlockerDepth) ||
            !(shadowDepthSpanMeters > 0.0f) || !(worldUnitsPerTexel > 0.0f) ||
            !(sourceAngularDiameterDegrees > 0.0f))
            return result;

        constexpr float Pi = 3.14159265358979323846f;
        const float angularRadius = sourceAngularDiameterDegrees *
            (Pi / 360.0f);
        const float tangent = std::tan(angularRadius);
        if (!std::isfinite(tangent) || !(tangent > 0.0f)) return result;
        const float receiverSeparationMeters =
            (receiverDepth - averageBlockerDepth) * shadowDepthSpanMeters;
        const float maximumRadius = (std::max)(0.0f,
            (std::min)(profile.maximumPenumbraTexels,
                projectMaximumPenumbraTexels));
        result.penumbraRadiusTexels = std::clamp(
            receiverSeparationMeters * tangent / worldUnitsPerTexel,
            0.0f, maximumRadius);
        result.blockerSearchRadiusTexels = result.penumbraRadiusTexels;
        result.blockerSearchSamples = profile.blockerSearchSamples;
        result.contactHardening = result.penumbraRadiusTexels > 0.0f;
        return result;
    }

    // Receiver-plane allowance as a slope (shadow_filter.glsl,
    // iridiumShadowReceiverPlaneReferenceAt): the configured clamp is the
    // correction allowed per shadow texel of tap distance, never less than one
    // texel's worth. A fixed allowance lets a sloped receiver count itself as a
    // blocker beyond a few texels of a wide search.
    [[nodiscard]] inline float shadowReceiverPlaneAllowance(
        float correctionPerTexel, float offsetTexels) noexcept {
        return correctionPerTexel * (std::max)(offsetTexels, 1.0f);
    }

    // Uniform cubic B-spline, support |x| < 2 (iridiumShadowCubicBSpline).
    [[nodiscard]] inline float shadowCubicBSpline(float x) noexcept {
        x = std::abs(x);
        if (x >= 2.0f) return 0.0f;
        if (x < 1.0f) return (4.0f - 6.0f * x * x + 3.0f * x * x * x) / 6.0f;
        const float t = 2.0f - x;
        return t * t * t / 6.0f;
    }

    // Narrow-penumbra hand-off (iridiumShadowSmoothFilterScale and the
    // IRIDIUM_SHADOW_SMOOTH_* constants): the B-spline filter's scale matches
    // the stochastic disk's per-axis variance r^2/4 + 1/6 (= scale^2/3) and is
    // never narrower than the fixed hard filter (variance 2/3, scale sqrt(2)).
    inline constexpr float kShadowSmoothBlendStartTexels = 1.5f;
    inline constexpr float kShadowSmoothLimitTexels = 2.0f;
    inline constexpr float kShadowHardFilterScale = 1.41421356237f;

    [[nodiscard]] inline float shadowSmoothFilterScale(
        float penumbraRadiusTexels) noexcept {
        return (std::max)(kShadowHardFilterScale, std::sqrt(0.75f *
            penumbraRadiusTexels * penumbraRadiusTexels + 0.5f));
    }

    // Blocker-search floor (iridiumShadowSearchRadius): the narrow filter's
    // widest footprint plus a texel of sampling margin. A receiver whose search
    // finds nothing is fully lit, so a search narrower than the filter cuts the
    // penumbra off along the shadow texel grid.
    inline constexpr float kShadowMinimumSearchRadiusTexels = 4.75f;

    [[nodiscard]] inline float shadowSearchRadius(float physicalRadiusTexels,
        float maximumRadiusTexels) noexcept {
        return (std::max)(std::clamp(physicalRadiusTexels, 0.0f,
            (std::max)(maximumRadiusTexels, 0.0f)),
            kShadowMinimumSearchRadiusTexels);
    }

    [[nodiscard]] inline ShadowContactFilterPlan localShadowFilterPlan(
        float receiverDistanceMeters, float averageBlockerDistanceMeters,
        float sourceRadiusMeters, float texelsPerRadian,
        ShadowFilterProfile profile,
        float projectMaximumPenumbraTexels) noexcept {
        ShadowContactFilterPlan result{
            .filterSamples = profile.filterSamples,
        };
        if (!profile.contactHardening || profile.blockerSearchSamples == 0 ||
            !(receiverDistanceMeters > averageBlockerDistanceMeters) ||
            !(averageBlockerDistanceMeters > 0.0f) ||
            !(sourceRadiusMeters > 0.0f) || !(texelsPerRadian > 0.0f))
            return result;

        // Similar triangles: an emitter radius R behind a blocker produces a
        // receiver-space penumbra R * (zr-zb) / zb. Dividing by receiver
        // distance converts that footprint to angle for spot/cube maps.
        const float penumbraAngle = sourceRadiusMeters *
            (receiverDistanceMeters - averageBlockerDistanceMeters) /
            (averageBlockerDistanceMeters * receiverDistanceMeters);
        const float maximumRadius = (std::max)(0.0f,
            (std::min)(profile.maximumPenumbraTexels,
                projectMaximumPenumbraTexels));
        result.penumbraRadiusTexels = std::clamp(
            penumbraAngle * texelsPerRadian, 0.0f, maximumRadius);
        result.blockerSearchRadiusTexels = shadowSearchRadius(
            sourceRadiusMeters / receiverDistanceMeters * texelsPerRadian,
            maximumRadius);
        result.blockerSearchSamples = profile.blockerSearchSamples;
        result.contactHardening = result.penumbraRadiusTexels > 0.0f;
        return result;
    }

} // namespace Iridium
