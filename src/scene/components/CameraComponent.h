#pragma once

#include <cstdint>

namespace Iridium {

    // M9c C1: a scene camera. TransformComponent owns position and orientation (the
    // camera looks down its local -Z with +Y up). Renderer-neutral authoring data; no
    // ImGui or renderer types. Derived values live in scene/components/PhysicalCamera.h.
    //
    // Projection always comes from the sensor and focal length (vertical sensor fit).
    // The true camera settings (aperture, shutter, ISO, focus, blades) are stored but
    // affect nothing until physicalEnabled is set (owner decision 2026-12-14: off by
    // default, because they change the image in a major, mainly artistic way). Each
    // physical effect then has its own switch and strength.
    struct CameraComponent {
        bool enabled = true;
        int32_t priority = 0;

        // Projection.
        float sensorWidthMm = 36.0f;
        float sensorHeightMm = 24.0f;
        float focalLengthMm = 29.0f;  // ~45 degrees vertical on a 24 mm sensor
        float nearMeters = 0.1f;
        float farMeters = 1000.0f;

        // True camera settings (inactive unless physicalEnabled).
        bool physicalEnabled = false;
        float apertureFNumber = 2.8f;
        float shutterSeconds = 1.0f / 60.0f;
        float iso = 100.0f;
        float focusDistanceMeters = 10.0f;
        int32_t apertureBlades = 7;       // fewer than 3 means a circular aperture
        float bladeCurvature = 0.0f;      // 0 straight blades, 1 circular
        float bladeRotationDegrees = 0.0f;

        // What the physical settings drive, and how strongly.
        bool driveExposure = true;
        float exposureInfluence = 1.0f;   // EV blend: 0 project exposure, 1 physical
        bool driveDepthOfField = true;
        float depthOfFieldStrength = 1.0f; // circle-of-confusion scale
        bool driveMotionBlur = true;
        float motionBlurStrength = 1.0f;   // shutter-derived blur-length scale
        bool driveVignette = true;
        float vignetteStrength = 1.0f;     // natural (cos^4) falloff scale
    };

} // namespace Iridium
