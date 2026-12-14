#pragma once

#include <array>
#include <cstdint>

#include <glm/glm.hpp>

namespace Iridium {

    struct CameraComponent;

    // M9c C1e: the shape of a camera's viewport gizmo, from its settings (owner
    // request 2026-12-14: the gizmo shows where the camera points and changes shape
    // with its settings). Pure geometry, editor-only; the viewport draws it.
    struct CameraGizmoGeometry {
        glm::vec3 position{ 0.0f };
        glm::vec3 forward{ 0.0f, 0.0f, -1.0f };
        glm::vec3 right{ 1.0f, 0.0f, 0.0f };
        glm::vec3 up{ 0.0f, 1.0f, 0.0f };

        // A small frustum "body" (the camera itself), the near plane, and the view
        // frustum out to a display distance (the far plane when it is close enough).
        std::array<glm::vec3, 4> body{};
        std::array<glm::vec3, 4> nearPlane{};
        std::array<glm::vec3, 4> extent{};
        float extentDistance = 0.0f;
        bool extentIsFarPlane = false;
        // Which way is up: a triangle above the body's top edge.
        std::array<glm::vec3, 3> upMarker{};

        // With the true camera settings on: the focus plane and the in-focus range
        // (thin lens, circle of confusion = sensor diagonal / 1500).
        bool physical = false;
        std::array<glm::vec3, 4> focusPlane{};
        float nearFocusLimit = 0.0f;
        float farFocusLimit = 0.0f;   // infinity at or beyond the hyperfocal distance
        bool farFocusInfinite = false;
        std::array<glm::vec3, 4> nearFocusPlane{};
        std::array<glm::vec3, 4> farFocusPlane{};   // valid when the far limit is finite

        // The aperture shape on the lens face (blade count, curvature, rotation);
        // its size grows with the aperture (smaller f-number).
        static constexpr uint32_t ApertureSamples = 64;
        std::array<glm::vec3, ApertureSamples> aperture{};
    };

    // Depth of field limits in metres for a thin lens: focal length and sensor in
    // millimetres, focus distance in metres. Far is +infinity at or beyond the
    // hyperfocal distance.
    void thinLensFocusLimits(float focalLengthMm, float fNumber, float sensorWidthMm,
        float sensorHeightMm, float focusDistanceMeters, float& nearMeters,
        float& farMeters);

    // Radius (0..1 of the outer circle) of the aperture outline at an angle: a
    // regular polygon of `blades` sides (fewer than 3: a circle), its sides bent
    // toward the circle by `curvature`, rotated by `rotationRadians`.
    [[nodiscard]] float apertureRadius(int32_t blades, float curvature,
        float rotationRadians, float angleRadians);

    // The gizmo of `camera` placed by its world transform (rigid; scale ignored),
    // for a render aspect (width / height) and a body length in world metres.
    // False for a degenerate transform.
    [[nodiscard]] bool cameraGizmoGeometry(const CameraComponent& camera,
        const glm::mat4& worldMatrix, float aspect, float bodyLength,
        float maximumExtent, CameraGizmoGeometry& result);

} // namespace Iridium
