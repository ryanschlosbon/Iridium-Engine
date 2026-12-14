// M9c C1e: the Inspector section of the Camera component (an InspectorPanel member
// kept out of InspectorPanel.cpp, which is near the file-size cap). Lens, the true
// camera settings (off by default; owner decision 2026-12-14) and what they drive,
// each with its own switch and strength. Edits are one undoable transaction across
// the selection.
#include "InspectorPanel.h"

#include "editor/CameraGizmoGeometry.h"
#include "editor/EditorSelectionState.h"
#include "editor/EditorTransactionService.h"
#include "imgui.h"
#include "scene/components/CameraComponent.h"
#include "scene/components/PhysicalCamera.h"
#include "scene/runtime/CameraComponentFields.h"

#include <array>
#include <cmath>
#include <numbers>
#include <string>

namespace {

    void tooltip(const char* text) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("%s", text);
    }

    struct SensorPreset {
        const char* name;
        float width;
        float height;
    };
    constexpr std::array<SensorPreset, 5> SensorPresets{ {
        { "Full frame (36 x 24)", 36.0f, 24.0f },
        { "Super 35 (24.89 x 18.66)", 24.89f, 18.66f },
        { "APS-C (23.6 x 15.6)", 23.6f, 15.6f },
        { "Micro Four Thirds (17.3 x 13)", 17.3f, 13.0f },
        { "Large format 65 (54.12 x 25.58)", 54.12f, 25.58f },
    } };

} // namespace

void InspectorPanel::drawCameraComponent(Iridium::EditorComponentDrawContext& context) {
    auto& camera = *static_cast<Iridium::CameraComponent*>(context.component);
    const Iridium::CameraComponent before = camera;
    const Entity entity = context.entity;
    resetEditActivity();
    bool changed = false;
    constexpr ImGuiSliderFlags Log = ImGuiSliderFlags_Logarithmic |
        ImGuiSliderFlags_AlwaysClamp;

    changed |= recordEditActivity(ImGui::Checkbox("Enabled", &camera.enabled));
    changed |= recordEditActivity(ImGui::DragInt("Priority", &camera.priority, 0.2f));
    tooltip("The enabled camera with the highest priority is the scene's active camera\n"
        "(the viewport's \"Active scene camera\" view). Ties go to the oldest entity.");

    if (ImGui::CollapsingHeader("Lens", ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= recordEditActivity(ImGui::DragFloat("Focal length (mm)",
            &camera.focalLengthMm, 0.2f, 1.0f, 2000.0f, "%.1f mm", Log));
        int preset = -1;
        for (size_t index = 0; index < SensorPresets.size(); ++index)
            if (SensorPresets[index].width == camera.sensorWidthMm &&
                SensorPresets[index].height == camera.sensorHeightMm)
                preset = static_cast<int>(index);
        const char* presetLabel = preset >= 0 ? SensorPresets[preset].name : "Custom";
        if (ImGui::BeginCombo("Sensor", presetLabel)) {
            for (size_t index = 0; index < SensorPresets.size(); ++index) {
                if (ImGui::Selectable(SensorPresets[index].name,
                        preset == static_cast<int>(index))) {
                    camera.sensorWidthMm = SensorPresets[index].width;
                    camera.sensorHeightMm = SensorPresets[index].height;
                    changed |= recordEditActivity(true);
                }
            }
            ImGui::EndCombo();
        }
        float sensor[2]{ camera.sensorWidthMm, camera.sensorHeightMm };
        if (ImGui::DragFloat2("Sensor size (mm)", sensor, 0.05f, 1.0f, 100.0f, "%.2f",
                ImGuiSliderFlags_AlwaysClamp)) {
            camera.sensorWidthMm = sensor[0];
            camera.sensorHeightMm = sensor[1];
            changed |= recordEditActivity(true);
        }
        tooltip("The height and focal length set the vertical field of view; the view's\n"
            "width follows the viewport's aspect.");
        ImGui::TextDisabled("Vertical field of view: %.1f degrees",
            Iridium::PhysicalCamera::verticalFovRadians(camera.sensorHeightMm,
                camera.focalLengthMm) * 180.0f / std::numbers::pi_v<float>);
        changed |= recordEditActivity(ImGui::DragFloat("Near plane (m)",
            &camera.nearMeters, 0.001f, 0.0001f, 100000.0f, "%.4f", Log));
        changed |= recordEditActivity(ImGui::DragFloat("Far plane (m)",
            &camera.farMeters, 1.0f, 0.001f, 10000000.0f, "%.1f", Log));
    }

    if (ImGui::CollapsingHeader("Camera settings", ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= recordEditActivity(ImGui::Checkbox("Use camera settings",
            &camera.physicalEnabled));
        tooltip("Aperture, shutter and ISO behave like a real camera's and can drive\n"
            "exposure, depth of field, motion blur and lens vignetting below.\n"
            "Off (the default): they are stored but change nothing.");
        ImGui::BeginDisabled(!camera.physicalEnabled);
        changed |= recordEditActivity(ImGui::DragFloat("Aperture",
            &camera.apertureFNumber, 0.05f, 0.5f, 128.0f, "f/%.1f", Log));
        float shutterDenominator = 1.0f / camera.shutterSeconds;
        if (ImGui::DragFloat("Shutter", &shutterDenominator, 1.0f, 1.0f / 60.0f,
                1000000.0f, "1/%.0f s", Log)) {
            camera.shutterSeconds = 1.0f / shutterDenominator;
            changed |= recordEditActivity(true);
        }
        changed |= recordEditActivity(ImGui::DragFloat("ISO", &camera.iso, 10.0f,
            1.0f, 10000000.0f, "%.0f", Log));
        changed |= recordEditActivity(ImGui::DragFloat("Focus distance (m)",
            &camera.focusDistanceMeters, 0.01f, 0.001f, 10000000.0f, "%.2f", Log));
        float nearLimit = 0.0f, farLimit = 0.0f;
        Iridium::thinLensFocusLimits(camera.focalLengthMm, camera.apertureFNumber,
            camera.sensorWidthMm, camera.sensorHeightMm, camera.focusDistanceMeters,
            nearLimit, farLimit);
        if (std::isfinite(farLimit))
            ImGui::TextDisabled("EV100 %.2f   In focus %.2f to %.2f m",
                Iridium::PhysicalCamera::ev100(camera), nearLimit, farLimit);
        else
            ImGui::TextDisabled("EV100 %.2f   In focus %.2f m to infinity",
                Iridium::PhysicalCamera::ev100(camera), nearLimit);
        changed |= recordEditActivity(ImGui::SliderInt("Aperture blades",
            &camera.apertureBlades, 0, 32, camera.apertureBlades < 3 ? "Circular" : "%d"));
        changed |= recordEditActivity(ImGui::SliderFloat("Blade curvature",
            &camera.bladeCurvature, 0.0f, 1.0f));
        changed |= recordEditActivity(ImGui::SliderFloat("Blade rotation (deg)",
            &camera.bladeRotationDegrees, -360.0f, 360.0f));
        ImGui::EndDisabled();
    }

    if (ImGui::CollapsingHeader("What the camera settings drive",
            ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BeginDisabled(!camera.physicalEnabled);
        const auto drive = [&](const char* label, bool& enabled, const char* strengthLabel,
            float& strength, float maximum, const char* help) {
            ImGui::PushID(label);
            changed |= recordEditActivity(ImGui::Checkbox(label, &enabled));
            tooltip(help);
            ImGui::BeginDisabled(!enabled);
            changed |= recordEditActivity(ImGui::SliderFloat(strengthLabel, &strength,
                0.0f, maximum, "%.2f", ImGuiSliderFlags_AlwaysClamp));
            ImGui::EndDisabled();
            ImGui::PopID();
        };
        drive("Exposure", camera.driveExposure, "Exposure influence",
            camera.exposureInfluence, 1.0f,
            "0: the project exposure (Auto or Manual). 1: exactly the camera's\n"
            "exposure. Between: a blend in stops.");
        drive("Depth of field", camera.driveDepthOfField, "Depth of field strength",
            camera.depthOfFieldStrength, 4.0f,
            "Scales the blur of out-of-focus areas (takes effect when depth of field\n"
            "is enabled; depth of field arrives in a later M9c slice).");
        drive("Motion blur", camera.driveMotionBlur, "Motion blur strength",
            camera.motionBlurStrength, 4.0f,
            "Scales the shutter-driven blur length (takes effect when motion blur is\n"
            "enabled; motion blur arrives in a later M9c slice).");
        drive("Lens vignette", camera.driveVignette, "Vignette strength",
            camera.vignetteStrength, 1.0f,
            "Scales the lens's natural corner darkening (arrives with the lens\n"
            "effects slice).");
        ImGui::EndDisabled();
    }

    if (!changed || !transactionService_) return;
    Iridium::CameraComponent after = camera;
    camera = before;
    if (!Iridium::cameraComponentValid(after)) return;
    const auto equalCamera = [](const Iridium::CameraComponent& lhs,
        const Iridium::CameraComponent& rhs) {
        return Iridium::componentFieldsEqual(Iridium::cameraComponentFields(), &lhs, &rhs);
    };
    Iridium::EditorTransaction edit;
    edit.label = "Edit Camera";
    edit.coalescingKey = "camera/" + std::to_string(entity.index()) + ":" +
        std::to_string(entity.generation()) + "/" + std::to_string(changedItemId_);
    edit.coalescingSession = coalescingSessionForLastEdit();
    const auto appendTarget = [&](Entity target) {
        auto* pool = context.registry.findPool<Iridium::CameraComponent>();
        if (!pool || !pool->has(target)) return;
        // Only the fields this edit changed reach the other selected cameras.
        const Iridium::CameraComponent targetBefore = pool->get(target);
        Iridium::CameraComponent targetAfter = targetBefore;
        Iridium::copyChangedComponentFields(Iridium::cameraComponentFields(), &before,
            &after, &targetAfter);
        if (!Iridium::cameraComponentValid(targetAfter)) return;
        edit.operations.push_back(Iridium::makeEditorValueOperation<
            Iridium::CameraComponent>("entity/camera",
                [&registry = context.registry, target]() -> Iridium::CameraComponent* {
                    auto* targetPool = registry.findPool<Iridium::CameraComponent>();
                    return targetPool && targetPool->has(target)
                        ? &targetPool->get(target) : nullptr;
                }, targetBefore, targetAfter, equalCamera));
    };
    if (selection_->selected().empty()) appendTarget(entity);
    else for (Entity target : selection_->selected()) appendTarget(target);
    (void)transactionService_->execute(std::move(edit));
}
