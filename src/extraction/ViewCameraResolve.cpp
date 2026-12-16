#include "extraction/ViewCameraResolve.h"

#include "ecs/Registry.h"
#include "extraction/RenderExtractor.h"
#include "scene/SceneWorld.h"
#include "scene/components/CameraComponent.h"
#include "scene/components/PhysicalCamera.h"
#include "scene/runtime/CameraComponentFields.h"

#include <cmath>
#include <numbers>
#include <optional>

namespace Iridium {

    Entity selectActiveCamera(const SceneWorld& world) {
        const auto* cameras = world.registry().findPool<CameraComponent>();
        if (!cameras) return Entity{};
        Entity best{};
        int32_t bestPriority = 0;
        std::optional<SceneEntityUuid> bestUuid;
        for (size_t index = 0; index < cameras->components.size(); ++index) {
            const CameraComponent& camera = cameras->components[index];
            if (!camera.enabled || !cameraComponentValid(camera)) continue;
            const Entity entity = cameras->entities[index];
            const std::optional<SceneEntityUuid> uuid =
                world.identities().persistentId(entity);
            bool better = best.isNull() || camera.priority > bestPriority;
            if (!better && camera.priority == bestPriority) {
                if (uuid && bestUuid) better = uuid->bytes() < bestUuid->bytes();
                else if (uuid != bestUuid) better = uuid.has_value();  // saved first
                else better = entity.index() < best.index();
            }
            if (better) {
                best = entity;
                bestPriority = camera.priority;
                bestUuid = uuid;
            }
        }
        return best;
    }

    PhysicalExposureInputs physicalExposureOf(const CameraComponent& camera) {
        if (!PhysicalCamera::drivesExposure(camera) || !cameraComponentValid(camera))
            return {};
        return { .active = true, .ev100 = PhysicalCamera::ev100(camera),
            .influence = camera.exposureInfluence };
    }

    PhysicalMotionBlurInputs physicalMotionBlurOf(const CameraComponent& camera) {
        if (!camera.enabled || !camera.physicalEnabled || !camera.driveMotionBlur ||
            !(camera.motionBlurStrength > 0.0f) || !cameraComponentValid(camera))
            return {};
        return { .active = true, .shutterSeconds = camera.shutterSeconds,
            .strength = camera.motionBlurStrength };
    }

    PhysicalDepthOfFieldInputs physicalDepthOfFieldOf(const CameraComponent& camera) {
        if (!PhysicalCamera::drivesDepthOfField(camera) || !cameraComponentValid(camera))
            return {};
        return { .active = true, .fNumber = camera.apertureFNumber,
            .focusDistanceMeters = camera.focusDistanceMeters,
            .sensorHeightMm = camera.sensorHeightMm, .apertureBlades = camera.apertureBlades,
            .bladeCurvature = camera.bladeCurvature,
            .bladeRotationDegrees = camera.bladeRotationDegrees,
            .strength = camera.depthOfFieldStrength };
    }

    PhysicalLensInputs physicalLensOf(const CameraComponent& camera) {
        if (!camera.enabled || !camera.physicalEnabled || !cameraComponentValid(camera))
            return {};
        PhysicalLensInputs lens{ .fNumber = camera.apertureFNumber, .aperture = true,
            .apertureBlades = camera.apertureBlades, .bladeCurvature = camera.bladeCurvature,
            .bladeRotationDegrees = camera.bladeRotationDegrees };
        if (PhysicalCamera::drivesVignette(camera)) {
            lens.vignette = true;
            lens.vignetteStrength = camera.vignetteStrength;
        }
        return lens;
    }

    bool renderCameraFromEntity(const CameraComponent& camera,
        const glm::mat4& worldMatrix, RenderCamera& result) {
        const glm::vec3 up(worldMatrix[1]);
        const glm::vec3 back(worldMatrix[2]);
        const float upLength = glm::length(up);
        const float backLength = glm::length(back);
        if (!std::isfinite(upLength) || !std::isfinite(backLength) ||
            upLength <= 1.0e-12f || backLength <= 1.0e-12f) return false;
        const glm::vec3 position(worldMatrix[3]);
        if (!std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(position.z)) return false;
        result.position = position;
        result.front = -back / backLength;
        result.up = up / upLength;
        result.verticalFovDegrees = PhysicalCamera::verticalFovRadians(
            camera.sensorHeightMm, camera.focalLengthMm) * 180.0f /
            std::numbers::pi_v<float>;
        result.nearPlane = camera.nearMeters;
        result.farPlane = camera.farMeters;
        return true;
    }

} // namespace Iridium
