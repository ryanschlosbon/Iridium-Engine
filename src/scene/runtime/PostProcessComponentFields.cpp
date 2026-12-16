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

        // M9c C5b (v1). Ranges as Color::sanitised.
        const std::array<ComponentField, 15> kGradingFields{ {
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
        } };

    } // namespace

    std::span<const ComponentField> postProcessVolumeFields() { return kVolumeFields; }
    std::span<const ComponentField> postExposureFields() { return kExposureFields; }
    std::span<const ComponentField> postBloomFields() { return kBloomFields; }
    std::span<const ComponentField> postGradingFields() { return kGradingFields; }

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

} // namespace Iridium
