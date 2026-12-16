#include "scene/runtime/PostProcessComponentFields.h"

#include "scene/components/PostProcessComponents.h"

#include <array>
#include <string_view>

namespace Iridium {
    namespace {

        constexpr std::array<std::string_view, 3> kShapeLabels{
            "Global", "Box", "Sphere" };

        using V = PostProcessVolumeComponent;
        using E = PostExposureComponent;
        using B = PostBloomComponent;
        using G = PostGradingComponent;
        using L = PostLensComponent;

        // Orders are the serialization and cooked orders (v1); append only.
        const std::array<ComponentField, 7> kVolumeFields{ {
            IRIDIUM_FIELD_BOOL(V, enabled, "enabled", "enabled", "Enabled"),
            IRIDIUM_FIELD_ENUM(V, shape, "shape", "shape", "Shape", kShapeLabels),
            IRIDIUM_FIELD_VEC3(V, boxHalfExtentsMeters, "box_half_extents_meters",
                "boxHalfExtentsMeters", "Box half extents (m)", 0.001f, 1000000.0f),
            IRIDIUM_FIELD_FLOAT(V, sphereRadiusMeters, "sphere_radius_meters",
                "sphereRadiusMeters", "Sphere radius (m)", 0.001f, 1000000.0f),
            IRIDIUM_FIELD_FLOAT(V, blendDistanceMeters, "blend_distance_meters",
                "blendDistanceMeters", "Blend distance (m)", 0.0f, 1000000.0f),
            IRIDIUM_FIELD_FLOAT(V, blendWeight, "blend_weight", "blendWeight",
                "Blend weight", 0.0f, 1.0f),
            IRIDIUM_FIELD_INT(V, priority, "priority", "priority", "Priority",
                -1000000, 1000000),
        } };

        const std::array<ComponentField, 13> kExposureFields{ {
            IRIDIUM_FIELD_BOOL(E, overrideCompensation, "override_compensation",
                "overrideCompensation", "Override compensation"),
            IRIDIUM_FIELD_FLOAT(E, compensationEv, "compensation_ev",
                "compensationEv", "Compensation (EV)", -16.0f, 16.0f),
            IRIDIUM_FIELD_BOOL(E, overrideLimits, "override_limits", "overrideLimits",
                "Override EV100 limits"),
            IRIDIUM_FIELD_FLOAT(E, minimumEv100, "minimum_ev100", "minimumEv100",
                "Minimum EV100", -20.0f, 40.0f),
            IRIDIUM_FIELD_FLOAT(E, maximumEv100, "maximum_ev100", "maximumEv100",
                "Maximum EV100", -20.0f, 40.0f),
            IRIDIUM_FIELD_BOOL(E, overrideSpeeds, "override_speeds", "overrideSpeeds",
                "Override adaptation speeds"),
            IRIDIUM_FIELD_FLOAT(E, speedUpEvPerSecond, "speed_up_ev_per_second",
                "speedUpEvPerSecond", "Speed up", 0.01f, 100.0f),
            IRIDIUM_FIELD_FLOAT(E, speedDownEvPerSecond, "speed_down_ev_per_second",
                "speedDownEvPerSecond", "Speed down", 0.01f, 100.0f),
            IRIDIUM_FIELD_BOOL(E, overridePercentiles, "override_percentiles",
                "overridePercentiles", "Override metering percentiles"),
            IRIDIUM_FIELD_FLOAT(E, lowPercentile, "low_percentile", "lowPercentile",
                "Low percentile", 0.0f, 1.0f),
            IRIDIUM_FIELD_FLOAT(E, highPercentile, "high_percentile", "highPercentile",
                "High percentile", 0.0f, 1.0f),
            IRIDIUM_FIELD_BOOL(E, overrideCentreWeight, "override_centre_weight",
                "overrideCentreWeight", "Override centre weighting"),
            IRIDIUM_FIELD_FLOAT(E, centreWeight, "centre_weight", "centreWeight",
                "Centre weighting", 0.0f, 1.0f),
        } };

        const std::array<ComponentField, 9> kBloomFields{ {
            IRIDIUM_FIELD_BOOL(B, overrideIntensity, "override_intensity",
                "overrideIntensity", "Override intensity"),
            IRIDIUM_FIELD_FLOAT(B, intensity, "intensity", "intensity", "Intensity",
                0.0f, 1.0f),
            IRIDIUM_FIELD_BOOL(B, overrideRadius, "override_radius", "overrideRadius",
                "Override radius"),
            IRIDIUM_FIELD_FLOAT(B, radius, "radius", "radius", "Radius", 0.0f, 1.0f),
            IRIDIUM_FIELD_BOOL(B, overrideThreshold, "override_threshold",
                "overrideThreshold", "Override threshold"),
            IRIDIUM_FIELD_FLOAT(B, threshold, "threshold", "threshold",
                "Threshold (exposed)", 0.0f, 65504.0f),
            IRIDIUM_FIELD_FLOAT(B, knee, "knee", "knee", "Knee (exposed)", 0.0f,
                65504.0f),
            IRIDIUM_FIELD_BOOL(B, overrideTint, "override_tint", "overrideTint",
                "Override tint"),
            IRIDIUM_FIELD_VEC3(B, tint, "tint", "tint", "Tint (linear AP1)", 0.0f,
                64.0f),
        } };

        // M9c C5b (v1); C5d perceptual set. Ranges as Color::sanitised.
        const std::array<ComponentField, 15 + 3 + 19 + 7 + 3> kGradingFields{ {
            IRIDIUM_FIELD_BOOL(G, overrideWhiteBalance, "override_white_balance",
                "overrideWhiteBalance", "Override white balance"),
            IRIDIUM_FIELD_FLOAT(G, temperatureKelvin, "temperature_k", "temperatureKelvin",
                "Temperature (K)", 1500.0f, 20000.0f),
            IRIDIUM_FIELD_FLOAT(G, tint, "tint", "tint", "Tint", -1.0f, 1.0f),
            IRIDIUM_FIELD_BOOL(G, overrideContrast, "override_contrast", "overrideContrast",
                "Override contrast"),
            IRIDIUM_FIELD_FLOAT(G, contrast, "contrast", "contrast", "Contrast", 0.0f, 4.0f),
            IRIDIUM_FIELD_BOOL(G, overrideSaturation, "override_saturation",
                "overrideSaturation", "Override saturation"),
            IRIDIUM_FIELD_FLOAT(G, saturation, "saturation", "saturation", "Saturation",
                0.0f, 4.0f),
            IRIDIUM_FIELD_BOOL(G, overrideCdl, "override_cdl", "overrideCdl", "Override CDL"),
            IRIDIUM_FIELD_VEC3(G, slope, "slope", "slope", "CDL slope", 0.0f, 8.0f),
            IRIDIUM_FIELD_VEC3(G, offset, "offset", "offset", "CDL offset", -1.0f, 1.0f),
            IRIDIUM_FIELD_VEC3(G, power, "power", "power", "CDL power", 0.1f, 8.0f),
            IRIDIUM_FIELD_BOOL(G, overrideLiftGammaGain, "override_lift_gamma_gain",
                "overrideLiftGammaGain", "Override lift / gamma / gain"),
            IRIDIUM_FIELD_VEC3(G, lift, "lift", "lift", "Lift", -1.0f, 1.0f),
            IRIDIUM_FIELD_VEC3(G, gamma, "gamma", "gamma", "Gamma", 0.1f, 8.0f),
            IRIDIUM_FIELD_VEC3(G, gain, "gain", "gain", "Gain", 0.0f, 8.0f),
            // M9c C5d: the perceptual set.
            IRIDIUM_FIELD_BOOL(G, overridePerceptual, "override_perceptual",
                "overridePerceptual", "Override perceptual saturation / vibrance"),
            IRIDIUM_FIELD_FLOAT(G, perceptualSaturation, "perceptual_saturation",
                "perceptualSaturation", "Perceptual saturation", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, vibrance, "vibrance", "vibrance", "Vibrance", -1.0f, 1.0f),
            IRIDIUM_FIELD_BOOL(G, overrideHueBands, "override_hue_bands", "overrideHueBands",
                "Override hue bands"),
            IRIDIUM_FIELD_FLOAT(G, redHueShift, "red_hue_shift", "redHueShift",
                "Red hue shift", -60.0f, 60.0f),
            IRIDIUM_FIELD_FLOAT(G, redSaturation, "red_saturation", "redSaturation",
                "Red saturation", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, redExposure, "red_exposure", "redExposure",
                "Red exposure (stops)", -4.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, yellowHueShift, "yellow_hue_shift", "yellowHueShift",
                "Yellow hue shift", -60.0f, 60.0f),
            IRIDIUM_FIELD_FLOAT(G, yellowSaturation, "yellow_saturation", "yellowSaturation",
                "Yellow saturation", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, yellowExposure, "yellow_exposure", "yellowExposure",
                "Yellow exposure (stops)", -4.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, greenHueShift, "green_hue_shift", "greenHueShift",
                "Green hue shift", -60.0f, 60.0f),
            IRIDIUM_FIELD_FLOAT(G, greenSaturation, "green_saturation", "greenSaturation",
                "Green saturation", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, greenExposure, "green_exposure", "greenExposure",
                "Green exposure (stops)", -4.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, cyanHueShift, "cyan_hue_shift", "cyanHueShift",
                "Cyan hue shift", -60.0f, 60.0f),
            IRIDIUM_FIELD_FLOAT(G, cyanSaturation, "cyan_saturation", "cyanSaturation",
                "Cyan saturation", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, cyanExposure, "cyan_exposure", "cyanExposure",
                "Cyan exposure (stops)", -4.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, blueHueShift, "blue_hue_shift", "blueHueShift",
                "Blue hue shift", -60.0f, 60.0f),
            IRIDIUM_FIELD_FLOAT(G, blueSaturation, "blue_saturation", "blueSaturation",
                "Blue saturation", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, blueExposure, "blue_exposure", "blueExposure",
                "Blue exposure (stops)", -4.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, magentaHueShift, "magenta_hue_shift", "magentaHueShift",
                "Magenta hue shift", -60.0f, 60.0f),
            IRIDIUM_FIELD_FLOAT(G, magentaSaturation, "magenta_saturation", "magentaSaturation",
                "Magenta saturation", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(G, magentaExposure, "magenta_exposure", "magentaExposure",
                "Magenta exposure (stops)", -4.0f, 4.0f),
            IRIDIUM_FIELD_BOOL(G, overrideZoneTints, "override_zone_tints", "overrideZoneTints",
                "Override shadow / midtone / highlight tints"),
            IRIDIUM_FIELD_FLOAT(G, shadowTintHue, "shadow_tint_hue", "shadowTintHue",
                "Shadow tint hue", -360.0f, 360.0f),
            IRIDIUM_FIELD_FLOAT(G, shadowTintStrength, "shadow_tint_strength", "shadowTintStrength",
                "Shadow tint strength", 0.0f, 1.0f),
            IRIDIUM_FIELD_FLOAT(G, midtoneTintHue, "midtone_tint_hue", "midtoneTintHue",
                "Midtone tint hue", -360.0f, 360.0f),
            IRIDIUM_FIELD_FLOAT(G, midtoneTintStrength, "midtone_tint_strength", "midtoneTintStrength",
                "Midtone tint strength", 0.0f, 1.0f),
            IRIDIUM_FIELD_FLOAT(G, highlightTintHue, "highlight_tint_hue", "highlightTintHue",
                "Highlight tint hue", -360.0f, 360.0f),
            IRIDIUM_FIELD_FLOAT(G, highlightTintStrength, "highlight_tint_strength", "highlightTintStrength",
                "Highlight tint strength", 0.0f, 1.0f),
            // M9c C5c: the look LUT.
            IRIDIUM_FIELD_BOOL(G, overrideLut, "override_lut", "overrideLut", "Override look LUT"),
            IRIDIUM_FIELD_ASSET(G, lut, "lut", "lut", "Look LUT"),
            IRIDIUM_FIELD_FLOAT(G, lutStrength, "lut_strength", "lutStrength", "LUT strength",
                0.0f, 1.0f),
        } };

        // M9c C9 (v1). Ranges as LensEffectsSettings.
        const std::array<ComponentField, 10> kLensFields{ {
            IRIDIUM_FIELD_BOOL(L, overrideVignette, "override_vignette", "overrideVignette",
                "Override vignette"),
            IRIDIUM_FIELD_FLOAT(L, vignetteIntensity, "vignette_intensity", "vignetteIntensity",
                "Vignette (stops at corner)", 0.0f, 4.0f),
            IRIDIUM_FIELD_FLOAT(L, vignetteFalloff, "vignette_falloff", "vignetteFalloff",
                "Vignette falloff", 0.5f, 8.0f),
            IRIDIUM_FIELD_BOOL(L, overrideChromaticAberration, "override_chromatic_aberration",
                "overrideChromaticAberration", "Override chromatic aberration"),
            IRIDIUM_FIELD_FLOAT(L, chromaticAberrationStrength, "chromatic_aberration_strength",
                "chromaticAberrationStrength", "Chromatic aberration", 0.0f, 2.0f),
            IRIDIUM_FIELD_BOOL(L, overrideGrain, "override_grain", "overrideGrain",
                "Override film grain"),
            IRIDIUM_FIELD_FLOAT(L, grainIntensity, "grain_intensity", "grainIntensity",
                "Grain intensity", 0.0f, 1.0f),
            IRIDIUM_FIELD_FLOAT(L, grainSize, "grain_size", "grainSize", "Grain size", 0.5f, 8.0f),
            IRIDIUM_FIELD_BOOL(L, overrideFlare, "override_flare", "overrideFlare",
                "Override lens flare"),
            IRIDIUM_FIELD_FLOAT(L, flareIntensity, "flare_intensity", "flareIntensity",
                "Flare intensity", 0.0f, 4.0f),
        } };

    } // namespace

    std::span<const ComponentField> postProcessVolumeFields() { return kVolumeFields; }
    std::span<const ComponentField> postExposureFields() { return kExposureFields; }
    std::span<const ComponentField> postBloomFields() { return kBloomFields; }
    std::span<const ComponentField> postGradingFields() { return kGradingFields; }
    std::span<const ComponentField> postLensFields() { return kLensFields; }

    bool postProcessVolumeValid(const PostProcessVolumeComponent& value) {
        return componentFieldsValid(kVolumeFields, &value);
    }

    bool postExposureValid(const PostExposureComponent& value) {
        return componentFieldsValid(kExposureFields, &value) &&
            value.minimumEv100 <= value.maximumEv100 &&
            value.lowPercentile < value.highPercentile;
    }

    bool postBloomValid(const PostBloomComponent& value) {
        return componentFieldsValid(kBloomFields, &value);
    }

    bool postGradingValid(const PostGradingComponent& value) {
        return componentFieldsValid(kGradingFields, &value);
    }

    bool postLensValid(const PostLensComponent& value) {
        return componentFieldsValid(kLensFields, &value);
    }

    void setPostGradingFromGrade(PostGradingComponent& c,
        const Color::ColorGrade& grade) noexcept {
        const Color::ColorGrade g = Color::sanitised(grade);
        c.overrideWhiteBalance = c.overrideContrast = c.overrideSaturation = true;
        c.overrideCdl = c.overrideLiftGammaGain = true;
        c.overridePerceptual = c.overrideHueBands = c.overrideZoneTints = true;
        c.temperatureKelvin = g.temperatureKelvin;
        c.tint = g.tint;
        c.contrast = g.contrast;
        c.saturation = g.saturation;
        c.slope = g.slope;
        c.offset = g.offset;
        c.power = g.power;
        c.lift = g.lift;
        c.gamma = g.gamma;
        c.gain = g.gain;
        c.perceptualSaturation = g.perceptualSaturation;
        c.vibrance = g.vibrance;
        float* bands[Color::HueBandCount][3] = {
            { &c.redHueShift, &c.redSaturation, &c.redExposure },
            { &c.yellowHueShift, &c.yellowSaturation, &c.yellowExposure },
            { &c.greenHueShift, &c.greenSaturation, &c.greenExposure },
            { &c.cyanHueShift, &c.cyanSaturation, &c.cyanExposure },
            { &c.blueHueShift, &c.blueSaturation, &c.blueExposure },
            { &c.magentaHueShift, &c.magentaSaturation, &c.magentaExposure } };
        for (int b = 0; b < Color::HueBandCount; ++b) {
            *bands[b][0] = g.hueBands[b].hueShiftDegrees;
            *bands[b][1] = g.hueBands[b].saturation;
            *bands[b][2] = g.hueBands[b].exposureStops;
        }
        c.shadowTintHue = g.shadowTint.hueDegrees;
        c.shadowTintStrength = g.shadowTint.strength;
        c.midtoneTintHue = g.midtoneTint.hueDegrees;
        c.midtoneTintStrength = g.midtoneTint.strength;
        c.highlightTintHue = g.highlightTint.hueDegrees;
        c.highlightTintStrength = g.highlightTint.strength;
        c.overrideLut = !g.lut.isNil();
        c.lut = g.lut;
        c.lutStrength = g.lutStrength;
    }


} // namespace Iridium
