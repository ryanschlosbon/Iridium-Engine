#include "editor/panels/core/ViewportSceneGizmos.h"

#include "editor/CameraGizmoGeometry.h"
#include "editor/panels/core/ViewportGizmoDraw.h"
#include "ecs/Registry.h"
#include "scene/components/CameraComponent.h"
#include "scene/components/PostProcessComponents.h"
#include "scene/components/TransformComponent.h"

#include <array>
#include <cmath>

namespace Iridium {
    namespace {

        using namespace EditorGizmo;

        // Camera body length and the farthest frustum extent drawn, in metres.
        constexpr float BodyLength = 0.45f;
        constexpr float MaximumExtent = 30.0f;

        [[nodiscard]] ImU32 withAlpha(ImU32 color, uint8_t alpha) {
            return (color & ~IM_COL32_A_MASK) |
                (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
        }

        void drawLoop(ImDrawList& list, const ViewportProjection& projection,
            const std::array<glm::vec3, 4>& corners, ImU32 color, float thickness) {
            for (size_t index = 0; index < corners.size(); ++index)
                drawWorldLine(list, projection, corners[index],
                    corners[(index + 1) % corners.size()], color, thickness);
        }

        [[nodiscard]] ViewportProjection projectionOf(const SceneGizmoContext& context) {
            return { .viewProjection = context.projection * context.view,
                .minimum = context.imageMinimum, .size = context.imageSize };
        }

        [[nodiscard]] glm::vec3 axis(const glm::mat4& transform, int column,
            glm::vec3 fallback) {
            const glm::vec3 value(transform[column]);
            const float length = glm::length(value);
            return std::isfinite(length) && length > 1.0e-6f ? value / length : fallback;
        }

    } // namespace

    void drawCameraGizmos(const SceneGizmoContext& context) {
        const auto* cameras = context.registry.findPool<CameraComponent>();
        const auto* transforms = context.registry.findPool<TransformComponent>();
        if (!cameras || !transforms || context.imageSize.x <= 0.0f ||
            context.imageSize.y <= 0.0f) return;
        ImDrawList& list = *ImGui::GetWindowDrawList();
        list.PushClipRect(context.imageMinimum, ImVec2(
            context.imageMinimum.x + context.imageSize.x,
            context.imageMinimum.y + context.imageSize.y), true);
        const ViewportProjection projection = projectionOf(context);
        for (size_t index = 0; index < cameras->components.size(); ++index) {
            const Entity entity = cameras->entities[index];
            if (entity == context.viewedCamera || !transforms->has(entity)) continue;
            const CameraComponent& camera = cameras->components[index];
            CameraGizmoGeometry g{};
            if (!cameraGizmoGeometry(camera, transforms->get(entity).worldMatrix,
                    context.renderAspect, BodyLength, MaximumExtent, g)) continue;
            const bool active = entity == context.activeCamera;
            const bool selected = entity == context.selected;
            ImU32 base = active ? IM_COL32(255, 176, 64, 255)
                : IM_COL32(190, 196, 210, 255);
            if (!camera.enabled) base = IM_COL32(120, 120, 128, 255);
            const float thickness = selected ? 2.4f : 1.5f;
            const uint8_t strong = selected || active ? 240 : 190;

            // Body, up marker, near plane and view frustum.
            drawLoop(list, projection, g.body, withAlpha(base, strong), thickness);
            for (const glm::vec3& corner : g.body)
                drawWorldLine(list, projection, g.position, corner,
                    withAlpha(base, strong), thickness);
            drawWorldLine(list, projection, g.upMarker[0], g.upMarker[1],
                withAlpha(base, strong), thickness);
            drawWorldLine(list, projection, g.upMarker[1], g.upMarker[2],
                withAlpha(base, strong), thickness);
            drawWorldLine(list, projection, g.upMarker[2], g.upMarker[0],
                withAlpha(base, strong), thickness);
            if (selected || active) {
                const uint8_t faint = selected ? 120 : 70;
                drawLoop(list, projection, g.nearPlane, withAlpha(base, faint), 1.0f);
                for (size_t corner = 0; corner < 4; ++corner)
                    drawWorldLine(list, projection, g.body[corner], g.extent[corner],
                        withAlpha(base, faint), 1.0f);
                drawLoop(list, projection, g.extent, withAlpha(base,
                    g.extentIsFarPlane ? faint : static_cast<uint8_t>(faint / 2)), 1.0f);
            }

            // Aperture shape on the lens face.
            for (uint32_t sample = 0; sample < CameraGizmoGeometry::ApertureSamples; ++sample)
                drawWorldLine(list, projection, g.aperture[sample],
                    g.aperture[(sample + 1) % CameraGizmoGeometry::ApertureSamples],
                    withAlpha(base, strong), 1.2f);

            // Focus plane and in-focus range (true camera settings on).
            if (g.physical && (selected || active)) {
                constexpr ImU32 Focus = IM_COL32(90, 220, 255, 230);
                drawLoop(list, projection, g.focusPlane, Focus, 1.8f);
                drawLoop(list, projection, g.nearFocusPlane, withAlpha(Focus, 110), 1.0f);
                if (!g.farFocusInfinite)
                    drawLoop(list, projection, g.farFocusPlane, withAlpha(Focus, 110), 1.0f);
            }
        }
        list.PopClipRect();
    }

    void drawSelectedVolumeGizmo(const SceneGizmoContext& context) {
        const auto* volumes = context.registry.findPool<PostProcessVolumeComponent>();
        const auto* transforms = context.registry.findPool<TransformComponent>();
        if (!volumes || !transforms || context.selected.isNull() ||
            !volumes->has(context.selected) || !transforms->has(context.selected) ||
            context.imageSize.x <= 0.0f || context.imageSize.y <= 0.0f) return;
        const PostProcessVolumeComponent& volume = volumes->get(context.selected);
        if (volume.shape == PostProcessVolumeShape::Global) return;
        const glm::mat4& world = transforms->get(context.selected).worldMatrix;
        const glm::vec3 centre(world[3]);
        const glm::vec3 x = axis(world, 0, { 1, 0, 0 });
        const glm::vec3 y = axis(world, 1, { 0, 1, 0 });
        const glm::vec3 z = axis(world, 2, { 0, 0, 1 });
        ImDrawList& list = *ImGui::GetWindowDrawList();
        list.PushClipRect(context.imageMinimum, ImVec2(
            context.imageMinimum.x + context.imageSize.x,
            context.imageMinimum.y + context.imageSize.y), true);
        const ViewportProjection projection = projectionOf(context);
        const ImU32 shape = volume.enabled ? IM_COL32(120, 230, 140, 235)
            : IM_COL32(120, 120, 128, 200);
        const ImU32 shell = withAlpha(shape, 110);
        const float blend = (std::max)(volume.blendDistanceMeters, 0.0f);
        if (volume.shape == PostProcessVolumeShape::Box) {
            drawWorldBox(list, projection, centre, x, y, z, volume.boxHalfExtentsMeters,
                shape, 2.0f);
            if (blend > 0.0f)
                drawWorldBox(list, projection, centre, x, y, z,
                    volume.boxHalfExtentsMeters + glm::vec3(blend), shell, 1.0f);
        }
        else {
            for (const float radius : { volume.sphereRadiusMeters,
                    volume.sphereRadiusMeters + blend }) {
                if (radius <= 0.0f || (radius != volume.sphereRadiusMeters && blend <= 0.0f))
                    continue;
                const ImU32 color = radius == volume.sphereRadiusMeters ? shape : shell;
                const float width = radius == volume.sphereRadiusMeters ? 2.0f : 1.0f;
                drawWorldRing(list, projection, centre, x * radius, y * radius, color, width);
                drawWorldRing(list, projection, centre, x * radius, z * radius, color, width);
                drawWorldRing(list, projection, centre, y * radius, z * radius, color, width);
            }
        }
        list.PopClipRect();
    }

} // namespace Iridium
