#pragma once

#include "ecs/Entity.h"
#include "imgui.h"

#include <glm/glm.hpp>

class Registry;

namespace Iridium {

    // M9c C1e: editor-only viewport gizmos for scene cameras and post-process
    // volumes, drawn over the scene image with the window draw list.
    struct SceneGizmoContext {
        Registry& registry;
        glm::mat4 view{ 1.0f };
        glm::mat4 projection{ 1.0f };
        ImVec2 imageMinimum{};
        ImVec2 imageSize{};
        float renderAspect = 16.0f / 9.0f;
        // The scene's active camera (highlighted), the camera the view renders
        // through (not drawn: it would sit on the eye), and the selection.
        Entity activeCamera{};
        Entity viewedCamera{};
        Entity selected{};
    };

    // Every camera: a frustum body pointing where it looks, its near plane, the view
    // frustum to its far plane (capped), an up marker, the aperture shape and, with
    // its true settings on, the focus plane and in-focus range.
    void drawCameraGizmos(const SceneGizmoContext& context);

    // The selected entity's post-process volume: its box or sphere and, fainter, the
    // blend shell at the blend distance outside it.
    void drawSelectedVolumeGizmo(const SceneGizmoContext& context);

} // namespace Iridium
