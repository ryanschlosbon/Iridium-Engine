#pragma once

#include "scene/components/CameraComponent.h"

#include <algorithm>
#include <cmath>

namespace Iridium::PhysicalCamera {

    // Vertical field of view from the sensor height and focal length (vertical fit).
    [[nodiscard]] inline float verticalFovRadians(float sensorHeightMm,
        float focalLengthMm) {
        return 2.0f * std::atan(0.5f * sensorHeightMm / focalLengthMm);
    }

    // Focal length that gives a vertical field of view on a sensor height (the
    // inverse, used to show the free camera's FOV as a focal length).
    [[nodiscard]] inline float focalLengthForVerticalFov(float sensorHeightMm,
        float verticalFovRadians) {
        return 0.5f * sensorHeightMm / std::tan(0.5f * verticalFovRadians);
    }

    // EV100 = log2(N^2 / t) - log2(S / 100) (ISO 2720 / Lagarde & de Rousiers).
    [[nodiscard]] inline float ev100(float fNumber, float shutterSeconds, float iso) {
        return std::log2(fNumber * fNumber / shutterSeconds) - std::log2(iso / 100.0f);
    }

    // Exposure multiplier for an EV100, in the auto meter's convention (M9.5: K = 12.5,
    // 0.18 key, multiplier = 0.18 / L with L = (K / 100) 2^EV100), so a physical camera
    // set to a scene's metered EV100 renders exactly as Auto does after adaptation
    // (plan decision D-C1b). 0.18 / 0.125 = 1.44.
    [[nodiscard]] inline float exposureMultiplier(float ev100Value) {
        return 1.44f * std::exp2(-ev100Value);
    }

    [[nodiscard]] inline float ev100(const CameraComponent& camera) {
        return ev100(camera.apertureFNumber, camera.shutterSeconds, camera.iso);
    }

    // True when the camera's physical settings drive this effect at all.
    [[nodiscard]] inline bool drivesExposure(const CameraComponent& camera) {
        return camera.enabled && camera.physicalEnabled && camera.driveExposure &&
            camera.exposureInfluence > 0.0f;
    }
    [[nodiscard]] inline bool drivesDepthOfField(const CameraComponent& camera) {
        return camera.enabled && camera.physicalEnabled && camera.driveDepthOfField &&
            camera.depthOfFieldStrength > 0.0f;
    }
    [[nodiscard]] inline bool drivesMotionBlur(const CameraComponent& camera) {
        return camera.enabled && camera.physicalEnabled && camera.driveMotionBlur &&
            camera.motionBlurStrength > 0.0f;
    }
    [[nodiscard]] inline bool drivesVignette(const CameraComponent& camera) {
        return camera.enabled && camera.physicalEnabled && camera.driveVignette &&
            camera.vignetteStrength > 0.0f;
    }

} // namespace Iridium::PhysicalCamera
