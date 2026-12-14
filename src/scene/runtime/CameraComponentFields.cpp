#include "scene/runtime/CameraComponentFields.h"

#include "scene/components/CameraComponent.h"

#include <array>

namespace Iridium {
    namespace {

        using C = CameraComponent;

        // Order is the serialization and cooked order (camera schema v1); append only.
        const std::array<ComponentField, 23> kCameraFields{ {
            IRIDIUM_FIELD_BOOL(C, enabled, "enabled", "enabled", "Enabled"),
            IRIDIUM_FIELD_INT(C, priority, "priority", "priority", "Priority",
                -1000000, 1000000),
            IRIDIUM_FIELD_FLOAT(C, sensorWidthMm, "sensor_width_mm", "sensorWidthMm",
                "Sensor width (mm)", 1.0f, 100.0f),
            IRIDIUM_FIELD_FLOAT(C, sensorHeightMm, "sensor_height_mm",
                "sensorHeightMm", "Sensor height (mm)", 1.0f, 100.0f),
            IRIDIUM_FIELD_FLOAT(C, focalLengthMm, "focal_length_mm", "focalLengthMm",
                "Focal length (mm)", 1.0f, 2000.0f),
            IRIDIUM_FIELD_FLOAT(C, nearMeters, "near_meters", "nearMeters",
                "Near plane (m)", 0.0001f, 100000.0f),
            IRIDIUM_FIELD_FLOAT(C, farMeters, "far_meters", "farMeters",
                "Far plane (m)", 0.001f, 10000000.0f),
            IRIDIUM_FIELD_BOOL(C, physicalEnabled, "physical_enabled",
                "physicalEnabled", "Use camera settings"),
            IRIDIUM_FIELD_FLOAT(C, apertureFNumber, "aperture_f_number",
                "apertureFNumber", "Aperture (f-number)", 0.5f, 128.0f),
            IRIDIUM_FIELD_FLOAT(C, shutterSeconds, "shutter_seconds",
                "shutterSeconds", "Shutter (s)", 0.000001f, 60.0f),
            IRIDIUM_FIELD_FLOAT(C, iso, "iso", "iso", "ISO", 1.0f, 10000000.0f),
            IRIDIUM_FIELD_FLOAT(C, focusDistanceMeters, "focus_distance_meters",
                "focusDistanceMeters", "Focus distance (m)", 0.001f, 10000000.0f),
            IRIDIUM_FIELD_INT(C, apertureBlades, "aperture_blades", "apertureBlades",
                "Aperture blades", 0, 32),
            IRIDIUM_FIELD_FLOAT(C, bladeCurvature, "blade_curvature",
                "bladeCurvature", "Blade curvature", 0.0f, 1.0f),
            IRIDIUM_FIELD_FLOAT(C, bladeRotationDegrees, "blade_rotation_degrees",
                "bladeRotationDegrees", "Blade rotation (deg)", -360.0f, 360.0f),
            IRIDIUM_FIELD_BOOL(C, driveExposure, "drive_exposure", "driveExposure",
                "Drive exposure"),
            IRIDIUM_FIELD_FLOAT(C, exposureInfluence, "exposure_influence",
                "exposureInfluence", "Exposure influence", 0.0f, 1.0f),
            IRIDIUM_FIELD_BOOL(C, driveDepthOfField, "drive_depth_of_field",
                "driveDepthOfField", "Drive depth of field"),
            IRIDIUM_FIELD_FLOAT(C, depthOfFieldStrength, "depth_of_field_strength",
                "depthOfFieldStrength", "Depth of field strength", 0.0f, 4.0f),
            IRIDIUM_FIELD_BOOL(C, driveMotionBlur, "drive_motion_blur",
                "driveMotionBlur", "Drive motion blur"),
            IRIDIUM_FIELD_FLOAT(C, motionBlurStrength, "motion_blur_strength",
                "motionBlurStrength", "Motion blur strength", 0.0f, 4.0f),
            IRIDIUM_FIELD_BOOL(C, driveVignette, "drive_vignette", "driveVignette",
                "Drive lens vignette"),
            IRIDIUM_FIELD_FLOAT(C, vignetteStrength, "vignette_strength",
                "vignetteStrength", "Vignette strength", 0.0f, 1.0f),
        } };

    } // namespace

    std::span<const ComponentField> cameraComponentFields() {
        return kCameraFields;
    }

    bool cameraComponentValid(const CameraComponent& camera) {
        return componentFieldsValid(cameraComponentFields(), &camera) &&
            camera.farMeters > camera.nearMeters;
    }

} // namespace Iridium
