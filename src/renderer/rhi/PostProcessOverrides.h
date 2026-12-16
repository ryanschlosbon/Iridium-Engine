#pragma once

#include "renderer/color/ColorGrade.h"
#include "renderer/rhi/RenderBackendConfig.h"

#include <array>
#include <cstdint>

namespace Iridium {

    // M9c C1c: one setting's post-process volume overrides, resolved once per view.
    // Volumes blend in priority order, each moving the value toward its own by its
    // weight: x' = lerp(x, v, w). A chain of such lerps is affine in the starting
    // value, so the resolved form is base * scale + offset. Extraction resolves it
    // without knowing the project defaults, and the backend applies it to its
    // current settings, so editor changes to the project defaults still take effect
    // immediately. With no volume, scale = 1 and offset = 0: the base value exactly.
    struct PostOverride {
        float scale = 1.0f;
        float offset = 0.0f;

        [[nodiscard]] float apply(float base) const noexcept {
            return base * scale + offset;
        }
        void blend(float target, float weight) noexcept {
            const float keep = 1.0f - weight;
            scale *= keep;
            offset = offset * keep + target * weight;
        }
        [[nodiscard]] bool identity() const noexcept {
            return scale == 1.0f && offset == 0.0f;
        }
    };

    // M9c C1d: the view camera's physical exposure (its aperture, shutter and ISO),
    // active only when the camera's true settings are enabled and drive exposure
    // (owner decision: off by default). Influence blends, in EV, from the project
    // exposure (0) to the physical exposure (1).
    struct PhysicalExposureInputs {
        bool active = false;
        float ev100 = 0.0f;
        float influence = 0.0f;
    };

    // Per-view overrides of the non-graph-shaping post settings. Settings that shape
    // the render graph (exposure mode, bloom on/off and levels) stay project-level:
    // a camera move never rebuilds the graph.
    struct PostProcessOverrides {
        // Display exposure EV (compensation in Auto mode, the exposure in Manual).
        PostOverride exposureEv{};
        PostOverride minimumEv100{};
        PostOverride maximumEv100{};
        PostOverride speedUpEvPerSecond{};
        PostOverride speedDownEvPerSecond{};
        PostOverride lowPercentile{};
        PostOverride highPercentile{};
        PostOverride centreWeight{};

        PostOverride bloomIntensity{};
        PostOverride bloomRadius{};
        PostOverride bloomThreshold{};
        PostOverride bloomKnee{};
        std::array<PostOverride, 3> bloomTint{};

        // M9c C5b: the volume and camera grade, resolved from the identity grade
        // (it applies before the project grade). White balance blends in mireds.
        PostOverride gradeMired{};
        PostOverride gradeTint{};
        PostOverride gradeContrast{};
        PostOverride gradeSaturation{};
        std::array<PostOverride, 3> gradeSlope{};
        std::array<PostOverride, 3> gradeOffset{};
        std::array<PostOverride, 3> gradePower{};
        std::array<PostOverride, 3> gradeLift{};
        std::array<PostOverride, 3> gradeGamma{};
        std::array<PostOverride, 3> gradeGain{};

        // Volumes (and the camera's own effects) that contributed a nonzero weight.
        uint32_t contributors = 0;

        [[nodiscard]] AutoExposureSettings apply(AutoExposureSettings base) const noexcept {
            base.minimumEv100 = minimumEv100.apply(base.minimumEv100);
            base.maximumEv100 = maximumEv100.apply(base.maximumEv100);
            base.speedUpEvPerSecond = speedUpEvPerSecond.apply(base.speedUpEvPerSecond);
            base.speedDownEvPerSecond =
                speedDownEvPerSecond.apply(base.speedDownEvPerSecond);
            base.lowPercentile = lowPercentile.apply(base.lowPercentile);
            base.highPercentile = highPercentile.apply(base.highPercentile);
            base.centreWeight = centreWeight.apply(base.centreWeight);
            return base;
        }

        // The blended volume/camera grade (the identity grade with no grading volume).
        [[nodiscard]] Color::ColorGrade volumeGrade() const noexcept {
            const Color::ColorGrade identity{};
            Color::ColorGrade g = identity;
            if (!gradeMired.identity())
                g.temperatureKelvin = 1.0e6f / gradeMired.apply(1.0e6f / identity.temperatureKelvin);
            g.tint = gradeTint.apply(identity.tint);
            g.contrast = gradeContrast.apply(identity.contrast);
            g.saturation = gradeSaturation.apply(identity.saturation);
            for (int c = 0; c < 3; ++c) {
                g.slope[c] = gradeSlope[c].apply(identity.slope[c]);
                g.offset[c] = gradeOffset[c].apply(identity.offset[c]);
                g.power[c] = gradePower[c].apply(identity.power[c]);
                g.lift[c] = gradeLift[c].apply(identity.lift[c]);
                g.gamma[c] = gradeGamma[c].apply(identity.gamma[c]);
                g.gain[c] = gradeGain[c].apply(identity.gain[c]);
            }
            return Color::sanitised(g);
        }

        [[nodiscard]] BloomSettings apply(BloomSettings base) const noexcept {
            base.intensity = bloomIntensity.apply(base.intensity);
            base.radius = bloomRadius.apply(base.radius);
            base.threshold = bloomThreshold.apply(base.threshold);
            base.knee = bloomKnee.apply(base.knee);
            for (size_t channel = 0; channel < 3; ++channel)
                base.tint[channel] = bloomTint[channel].apply(base.tint[channel]);
            return base;
        }
    };

} // namespace Iridium
