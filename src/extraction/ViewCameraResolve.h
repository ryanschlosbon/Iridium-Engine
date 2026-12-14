#pragma once

#include "ecs/Entity.h"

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

} // namespace Iridium
