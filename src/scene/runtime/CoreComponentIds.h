#pragma once

#include <string_view>

namespace Iridium {

    inline constexpr std::string_view CoreNameComponentId =
        "iridium.component.name";
    inline constexpr std::string_view CoreTransformComponentId =
        "iridium.component.transform";
    inline constexpr std::string_view CoreRelationshipComponentId =
        "iridium.component.relationship";
    inline constexpr std::string_view CoreMeshComponentId =
        "iridium.component.mesh";
    inline constexpr std::string_view CoreLightComponentId =
        "iridium.component.light";
    inline constexpr std::string_view CoreSkyComponentId =
        "iridium.component.sky";
    inline constexpr std::string_view CoreReflectionProbeComponentId =
        "iridium.component.reflection_probe";
    inline constexpr std::string_view CoreBakedLightingSetComponentId =
        "iridium.component.baked_lighting_set";
    inline constexpr std::string_view CoreCameraComponentId =
        "iridium.component.camera";
    inline constexpr std::string_view CorePostProcessVolumeComponentId =
        "iridium.component.post_process_volume";
    inline constexpr std::string_view CorePostExposureComponentId =
        "iridium.component.post_exposure";
    inline constexpr std::string_view CorePostBloomComponentId =
        "iridium.component.post_bloom";
    inline constexpr std::string_view CorePostGradingComponentId =
        "iridium.component.post_grading";
    inline constexpr std::string_view CorePostLensComponentId =
        "iridium.component.post_lens";

} // namespace Iridium
