#pragma once

#include "core/types/AssetGuid.h"

#include <cstdint>

#include <glm/glm.hpp>

namespace Iridium {

    // M9c C1c: post-process volumes and effect components. Renderer-neutral
    // authoring data; no ImGui or renderer types.
    //
    // A PostProcessVolumeComponent says where and how strongly an entity's effect
    // components apply: everywhere (Global) or inside a box or sphere around the
    // entity's transform, fading over blendDistanceMeters outside the shape, scaled
    // by blendWeight. Volumes blend in ascending priority (ties by entity UUID), each
    // overridden field moving toward the volume's value by its weight.
    //
    // Effect components (exposure, bloom; grading, depth of field, motion blur and
    // lens components arrive with their slices) sit on a volume entity or on a camera
    // entity (the camera's own look, applied after every volume at full weight). Each
    // field has its own override switch: a volume changes only what it overrides and
    // leaves everything else at the project default or the volumes below it.
    enum class PostProcessVolumeShape : int32_t {
        Global = 0,
        Box = 1,
        Sphere = 2,
    };

    struct PostProcessVolumeComponent {
        bool enabled = true;
        PostProcessVolumeShape shape = PostProcessVolumeShape::Global;
        glm::vec3 boxHalfExtentsMeters{ 5.0f };
        float sphereRadiusMeters = 5.0f;
        float blendDistanceMeters = 1.0f;
        float blendWeight = 1.0f;
        int32_t priority = 0;
    };

    // Auto-exposure and exposure compensation (the project's Display exposure EV is
    // the compensation in Auto mode and the exposure in Manual mode).
    struct PostExposureComponent {
        bool overrideCompensation = false;
        float compensationEv = 0.0f;
        bool overrideLimits = false;
        float minimumEv100 = -10.0f;
        float maximumEv100 = 20.0f;
        bool overrideSpeeds = false;
        float speedUpEvPerSecond = 2.0f;
        float speedDownEvPerSecond = 1.0f;
        bool overridePercentiles = false;
        float lowPercentile = 0.10f;
        float highPercentile = 0.90f;
        bool overrideCentreWeight = false;
        float centreWeight = 0.0f;
    };

    // Bloom amount and shape (whether bloom runs at all, and its level count, stay
    // project settings: they shape the render graph, which a camera move never
    // rebuilds).
    struct PostBloomComponent {
        bool overrideIntensity = false;
        float intensity = 0.04f;
        bool overrideRadius = false;
        float radius = 0.6f;
        bool overrideThreshold = false;
        float threshold = 0.0f;
        float knee = 0.0f;
        bool overrideTint = false;
        glm::vec3 tint{ 1.0f };
    };

    // M9c C5b: a scene-referred grade on a volume (or the camera's own). Volume and
    // camera grades apply to the scene before the project grade, which stays the
    // final look; their blended result is the identity grade where no volume reaches.
    // Values as Color::ColorGrade (white balance, then ACEScct contrast, saturation,
    // ASC CDL and lift / gamma / gain); each group has its own override switch.
    struct PostGradingComponent {
        bool overrideWhiteBalance = false;
        float temperatureKelvin = 6504.0f;
        float tint = 0.0f;
        bool overrideContrast = false;
        float contrast = 1.0f;
        bool overrideSaturation = false;
        float saturation = 1.0f;
        bool overrideCdl = false;
        glm::vec3 slope{ 1.0f };
        glm::vec3 offset{ 0.0f };
        glm::vec3 power{ 1.0f };
        bool overrideLiftGammaGain = false;
        glm::vec3 lift{ 0.0f };
        glm::vec3 gamma{ 1.0f };
        glm::vec3 gain{ 1.0f };
        // M9c C5d: the perceptual set (OKLab), as Color::ColorGrade.
        bool overridePerceptual = false;
        float perceptualSaturation = 1.0f;
        float vibrance = 0.0f;
        bool overrideHueBands = false;
        float redHueShift = 0.0f;
        float redSaturation = 1.0f;
        float redExposure = 0.0f;
        float yellowHueShift = 0.0f;
        float yellowSaturation = 1.0f;
        float yellowExposure = 0.0f;
        float greenHueShift = 0.0f;
        float greenSaturation = 1.0f;
        float greenExposure = 0.0f;
        float cyanHueShift = 0.0f;
        float cyanSaturation = 1.0f;
        float cyanExposure = 0.0f;
        float blueHueShift = 0.0f;
        float blueSaturation = 1.0f;
        float blueExposure = 0.0f;
        float magentaHueShift = 0.0f;
        float magentaSaturation = 1.0f;
        float magentaExposure = 0.0f;
        bool overrideZoneTints = false;
        float shadowTintHue = 0.0f;
        float shadowTintStrength = 0.0f;
        float midtoneTintHue = 0.0f;
        float midtoneTintStrength = 0.0f;
        float highlightTintHue = 0.0f;
        float highlightTintStrength = 0.0f;
        // M9c C5c: an authored look LUT (iridium.color-lut asset), applied last.
        // Overlapping volumes with different LUTs: the later one (higher priority,
        // then the camera) wins; its strength blends in from 0 with the weight.
        bool overrideLut = false;
        AssetGuid lut{};
        float lutStrength = 1.0f;
    };

    // M9c C9: lens effects on a volume (or the camera's own). An override moves the
    // project's effective value toward the volume's (an effect switched off in the
    // project has strength 0 there, so a volume can switch it on locally). Flare
    // intensity applies only while the project's flare pass runs (graph-shaping).
    struct PostLensComponent {
        bool overrideVignette = false;
        float vignetteIntensity = 1.0f;     // stops at the corner
        float vignetteFalloff = 2.5f;
        bool overrideChromaticAberration = false;
        float chromaticAberrationStrength = 0.5f;
        bool overrideGrain = false;
        float grainIntensity = 0.3f;
        float grainSize = 1.0f;
        bool overrideFlare = false;
        float flareIntensity = 1.0f;
    };

} // namespace Iridium
