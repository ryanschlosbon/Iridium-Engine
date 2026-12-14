#pragma once

#include "ecs/Entity.h"
#include "renderer/rhi/PostProcessOverrides.h"

#include <glm/glm.hpp>

namespace Iridium {

    class SceneWorld;
    struct CameraComponent;
    struct RenderCamera;

    // M9c C1b: the scene's active camera, the enabled CameraComponent with the
    // highest priority; ties go to the lowest entity UUID, then the lowest entity
    // index (unsaved entities), so the choice never depends on ECS storage order.
    // A null Entity when the scene has none.
    [[nodiscard]] Entity selectActiveCamera(const SceneWorld& world);

    // The view of a camera entity: position from its world transform, looking down
    // its local -Z with local +Y up (rigid frame; scale ignored), vertical field of
    // view from the sensor height and focal length, and its clip planes. False when
    // the transform is degenerate.
    [[nodiscard]] bool renderCameraFromEntity(const CameraComponent& camera,
        const glm::mat4& worldMatrix, RenderCamera& result);

    // M9c C1d: a camera's physical exposure inputs: active only when the camera is
    // enabled, its true settings are on, it drives exposure and its influence is
    // positive (PhysicalCamera::drivesExposure).
    [[nodiscard]] PhysicalExposureInputs physicalExposureOf(const CameraComponent& camera);

} // namespace Iridium
