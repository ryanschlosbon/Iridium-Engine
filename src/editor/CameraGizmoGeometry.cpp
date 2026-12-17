#include "editor/CameraGizmoGeometry.h"

#include "scene/components/CameraComponent.h"
#include "scene/components/PhysicalCamera.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace Iridium {
    namespace {

        [[nodiscard]] std::array<glm::vec3, 4> rectangle(const CameraGizmoGeometry& g,
            float distance, float tanHalfVertical, float aspect) {
            const float halfHeight = distance * tanHalfVertical;
            const float halfWidth = halfHeight * aspect;
            const glm::vec3 centre = g.position + g.forward * distance;
            return { centre - g.right * halfWidth + g.up * halfHeight,
                centre + g.right * halfWidth + g.up * halfHeight,
                centre + g.right * halfWidth - g.up * halfHeight,
                centre - g.right * halfWidth - g.up * halfHeight };
        }

    } // namespace

    void thinLensFocusLimits(float focalLengthMm, float fNumber, float sensorWidthMm,
        float sensorHeightMm, float focusDistanceMeters, float& nearMeters,
        float& farMeters) {
        const double f = static_cast<double>(focalLengthMm) * 1.0e-3;
        const double c = std::hypot(static_cast<double>(sensorWidthMm),
            static_cast<double>(sensorHeightMm)) / 1500.0 * 1.0e-3;
        const double n = (std::max)(static_cast<double>(fNumber), 1.0e-3);
        const double s = (std::max)(static_cast<double>(focusDistanceMeters), f * 1.0001);
        const double hyperfocal = f * f / (n * c) + f;
        nearMeters = static_cast<float>(s * (hyperfocal - f) / (hyperfocal + s - 2.0 * f));
        farMeters = s >= hyperfocal ? std::numeric_limits<float>::infinity()
            : static_cast<float>(s * (hyperfocal - f) / (hyperfocal - s));
    }

    float apertureRadius(int32_t blades, float curvature, float rotationRadians,
        float angleRadians) {
        if (blades < 3) return 1.0f;
        const float sector = 2.0f * std::numbers::pi_v<float> / static_cast<float>(blades);
        float local = std::fmod(angleRadians - rotationRadians, sector);
        if (local < 0.0f) local += sector;
        // A regular polygon whose vertices lie on the unit circle.
        const float polygon = std::cos(0.5f * sector) / std::cos(local - 0.5f * sector);
        return polygon + (1.0f - polygon) * std::clamp(curvature, 0.0f, 1.0f);
    }

    bool cameraGizmoGeometry(const CameraComponent& camera, const glm::mat4& worldMatrix,
        float aspect, float bodyLength, float maximumExtent, CameraGizmoGeometry& result) {
        const glm::vec3 up(worldMatrix[1]);
        const glm::vec3 back(worldMatrix[2]);
        const float upLength = glm::length(up);
        const float backLength = glm::length(back);
        if (!(upLength > 1.0e-12f) || !(backLength > 1.0e-12f) ||
            !std::isfinite(upLength) || !std::isfinite(backLength) ||
            !(aspect > 0.0f) || !std::isfinite(aspect)) return false;
        CameraGizmoGeometry g{};
        g.position = glm::vec3(worldMatrix[3]);
        g.forward = -back / backLength;
        g.up = up / upLength;
        g.right = glm::normalize(glm::cross(g.forward, g.up));
        const float tanHalf = std::tan(0.5f * PhysicalCamera::verticalFovRadians(
            camera.sensorHeightMm, camera.focalLengthMm));

        g.body = rectangle(g, bodyLength, tanHalf, aspect);
        g.nearPlane = rectangle(g, camera.nearMeters, tanHalf, aspect);
        g.extentIsFarPlane = camera.farMeters <= maximumExtent;
        g.extentDistance = (std::min)(camera.farMeters, maximumExtent);
        g.extent = rectangle(g, g.extentDistance, tanHalf, aspect);
        const float bodyHalfHeight = bodyLength * tanHalf;
        const glm::vec3 topCentre = g.position + g.forward * bodyLength +
            g.up * bodyHalfHeight;
        const float marker = (std::max)(bodyHalfHeight * 0.45f, 0.01f);
        g.upMarker = { topCentre - g.right * marker, topCentre + g.right * marker,
            topCentre + g.up * marker };

        g.physical = camera.physicalEnabled;
        if (g.physical) {
            g.focusPlane = rectangle(g, camera.focusDistanceMeters, tanHalf, aspect);
            thinLensFocusLimits(camera.focalLengthMm, camera.apertureFNumber,
                camera.sensorWidthMm, camera.sensorHeightMm, camera.focusDistanceMeters,
                g.nearFocusLimit, g.farFocusLimit);
            g.farFocusInfinite = !std::isfinite(g.farFocusLimit);
            g.nearFocusPlane = rectangle(g, g.nearFocusLimit, tanHalf, aspect);
            if (!g.farFocusInfinite)
                g.farFocusPlane = rectangle(g, g.farFocusLimit, tanHalf, aspect);
        }

        // The aperture on the lens face, scaled with the relative aperture (f/2.8 is
        // the reference size; clamped so very small or large stops stay readable).
        const float outer = bodyHalfHeight * 0.85f *
            std::clamp(std::sqrt(2.8f / (std::max)(camera.apertureFNumber, 0.5f)),
                0.2f, 1.4f);
        const glm::vec3 lens = g.position + g.forward * (bodyLength * 0.02f);
        const float rotation = camera.bladeRotationDegrees *
            std::numbers::pi_v<float> / 180.0f;
        for (uint32_t index = 0; index < CameraGizmoGeometry::ApertureSamples; ++index) {
            const float angle = 2.0f * std::numbers::pi_v<float> *
                static_cast<float>(index) / static_cast<float>(CameraGizmoGeometry::ApertureSamples);
            const float radius = outer * apertureRadius(camera.apertureBlades,
                camera.bladeCurvature, rotation, angle);
            g.aperture[index] = lens + (g.right * std::cos(angle) +
                g.up * std::sin(angle)) * radius;
        }
        result = g;
        return true;
    }

} // namespace Iridium
