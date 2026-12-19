// M9d D4: the Inspector section of the Light component (an InspectorPanel member
// kept out of InspectorPanel.cpp, which is near the file-size cap). Type, colour
// from RGB or from a temperature with a tint, photometric intensity, shadows and
// shape. Edits are one undoable transaction across the selection (editor/LightEdit.h).
#include "InspectorPanel.h"

#include "editor/EditorSelectionState.h"
#include "editor/EditorTransactionService.h"
#include "editor/EditorTransformSettings.h"
#include "editor/LightEdit.h"
#include "editor/Reflection.h"
#include "imgui.h"
#include "renderer/color/SceneColor.h"
#include "renderer/color/Spectral.h"
#include "scene/components/LightComponent.h"
#include "scene/lighting/LightPhotometry.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <string>

namespace {

    void tooltip(const char* text) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("%s", text);
    }

    bool dragPositiveUnbounded(const char* label, float& value,
        float speedScale = 0.01f) {
        const float speed = (std::max)(0.001f, std::abs(value) * speedScale);
        return ImGui::DragFloat(label, &value, speed, 0.0f, FLT_MAX,
            "%.6g", ImGuiSliderFlags_AlwaysClamp);
    }

    struct TemperaturePreset {
        const char* name;
        float kelvin;
        float duv;
        const char* note;
    };
    constexpr std::array<TemperaturePreset, 5> TemperaturePresets{ {
        { "Candle", 1'900.0f, 0.0f, "A candle flame: 1,900 K." },
        { "Tungsten", 3'200.0f, 0.0f, "Studio tungsten: 3,200 K." },
        { "Daylight", 5'600.0f, 0.0f, "Photographic daylight: 5,600 K." },
        { "D65", 6'504.0f, 0.0032f,
            "The D65 daylight white: 6,504 K with a tint of +0.0032.\n"
            "The same colour as an RGB white light." },
        { "Shade", 8'000.0f, 0.0f, "Open shade under a blue sky: 8,000 K." },
    } };

} // namespace

void InspectorPanel::drawLightComponent(
    Iridium::EditorComponentDrawContext& context) {
    auto& light = *static_cast<LightComponent*>(context.component);
    const LightComponent before = light;
    const Entity entity = context.entity;
    resetEditActivity();
    bool changed = false;
    int type = static_cast<int>(light.type);
    if (ImGui::Combo("Type", &type,
            "Directional\0Point\0Spot\0Area (unsupported)\0")) {
        light.type = static_cast<LightType>(type);
        changed |= recordEditActivity(true);
    }
    // M9d D4: the colour comes from an RGB value or from a temperature. Both are
    // kept, so switching back and forth loses nothing, and the intensity below is
    // the same lux or candela value either way.
    int colorMode = static_cast<int>(light.colorMode);
    if (ImGui::Combo("Colour from", &colorMode, "RGB\0Temperature\0")) {
        light.colorMode = static_cast<LightColorMode>(colorMode);
        changed |= recordEditActivity(true);
    }
    tooltip("RGB: a picked colour.\nTemperature: the colour of a glowing body at that "
        "temperature in kelvin,\ncomputed from physics. Warm colours that sRGB cannot "
        "show are kept.");
    if (light.colorMode == LightColorMode::Temperature) {
        float kelvin = light.colorTemperatureKelvin;
        if (ImGui::SliderFloat("Temperature (K)", &kelvin,
                LightComponent::MinimumColorTemperatureKelvin,
                LightComponent::MaximumColorTemperatureKelvin, "%.0f",
                ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
            light.colorTemperatureKelvin = kelvin;
            changed |= recordEditActivity(true);
        }
        tooltip("Lower is warmer (candle about 1,900 K, tungsten 3,200 K);\n"
            "higher is cooler (daylight 5,600 K, blue sky 10,000 K and up).\n"
            "Ctrl+click to type a value.");
        for (size_t index = 0; index < TemperaturePresets.size(); ++index) {
            const TemperaturePreset& preset = TemperaturePresets[index];
            if (index > 0) ImGui::SameLine();
            if (ImGui::SmallButton(preset.name)) {
                light.colorTemperatureKelvin = preset.kelvin;
                light.colorTintDuv = preset.duv;
                changed |= recordEditActivity(true);
            }
            tooltip(preset.note);
        }
        float duv = light.colorTintDuv;
        if (ImGui::DragFloat("Tint (Duv)", &duv, 0.0002f,
                -LightComponent::MaximumColorTintDuv,
                LightComponent::MaximumColorTintDuv, "%+.4f",
                ImGuiSliderFlags_AlwaysClamp)) {
            light.colorTintDuv = duv;
            changed |= recordEditActivity(true);
        }
        tooltip("How far the colour sits from an ideal glowing body: positive is greener,\n"
            "negative more magenta. 0 is the ideal. Real white lamps are within about\n"
            "+-0.006; a full plus-green or minus-green gel is about +-0.014.");
        // A preview: the colour under the CIE 1931 observer, clipped to sRGB.
        const Iridium::Color::Vec3 scene = Iridium::Color::blackbodyAcesCg(
            light.colorTemperatureKelvin, light.colorTintDuv);
        const Iridium::Color::Rgb linear = Iridium::Color::acesCgToLinearSrgb(
            { scene[0], scene[1], scene[2] });
        const double peak = (std::max)({ linear.r, linear.g, linear.b, 1.0e-6 });
        const bool outside = linear.r < 0.0 || linear.g < 0.0 || linear.b < 0.0;
        const ImVec4 swatch(
            static_cast<float>(Iridium::Color::encodeSrgb(std::clamp(linear.r / peak, 0.0, 1.0))),
            static_cast<float>(Iridium::Color::encodeSrgb(std::clamp(linear.g / peak, 0.0, 1.0))),
            static_cast<float>(Iridium::Color::encodeSrgb(std::clamp(linear.b / peak, 0.0, 1.0))),
            1.0f);
        ImGui::ColorButton("##light-temperature-preview", swatch,
            ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
            ImVec2(ImGui::GetFrameHeight() * 2.0f, ImGui::GetFrameHeight()));
        ImGui::SameLine();
        ImGui::TextDisabled(outside ? "Preview (more saturated than sRGB shows)"
            : "Preview");
    }
    else {
        glm::vec3 displayColor = Iridium::linearRec709ToSrgb(
            light.colorLinearRec709);
        if (Reflection::DrawColor("Color (sRGB display)", displayColor)) {
            light.colorLinearRec709 = Iridium::srgbToLinearRec709(displayColor);
            changed |= recordEditActivity(true);
        }
    }
    if (light.type == LightType::Directional) {
        float displayedIntensity = directionalIntensityKilolux_
            ? light.illuminanceLux / 1000.0f : light.illuminanceLux;
        ImGui::SetNextItemWidth(-56.0f);
        if (dragPositiveUnbounded("##directional-intensity",
                displayedIntensity)) {
            light.illuminanceLux = directionalIntensityKilolux_
                ? displayedIntensity * 1000.0f : displayedIntensity;
            changed |= recordEditActivity(true);
        }
        ImGui::SameLine();
        if (ImGui::Button(directionalIntensityKilolux_ ? "klx" : "lx",
                ImVec2(46.0f, 0.0f))) {
            directionalIntensityKilolux_ = !directionalIntensityKilolux_;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Switch between lux and kilolux display. The stored physical value remains lux and has no editor cap.");
        }
        ImGui::TextDisabled("Illuminance (%s)",
            directionalIntensityKilolux_ ? "klx" : "lx");
        Reflection::ExplainTextEntry();
        if (ImGui::Button("Moon 0.25 lx")) {
            light.illuminanceLux = 0.25f;
            changed |= recordEditActivity(true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Overcast 20k lx")) {
            light.illuminanceLux = 20'000.0f;
            changed |= recordEditActivity(true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Sun 100k lx")) {
            light.illuminanceLux = 100'000.0f;
            changed |= recordEditActivity(true);
        }
    }
    else {
        float displayedIntensity = localIntensityLumens_
            ? (light.type == LightType::Spot
                ? Iridium::spotLumensFromCandela(
                    light.luminousIntensityCandela,
                    light.innerConeDegrees, light.outerConeDegrees)
                : Iridium::pointLumensFromCandela(
                    light.luminousIntensityCandela))
            : light.luminousIntensityCandela;
        ImGui::SetNextItemWidth(-56.0f);
        if (dragPositiveUnbounded("##local-light-intensity",
                displayedIntensity)) {
            light.luminousIntensityCandela = localIntensityLumens_
                ? (light.type == LightType::Spot
                    ? Iridium::spotCandelaFromLumens(displayedIntensity,
                        light.innerConeDegrees, light.outerConeDegrees)
                    : Iridium::pointCandelaFromLumens(displayedIntensity))
                : displayedIntensity;
            changed |= recordEditActivity(true);
        }
        ImGui::SameLine();
        if (ImGui::Button(localIntensityLumens_ ? "lm" : "cd",
                ImVec2(46.0f, 0.0f))) {
            localIntensityLumens_ = !localIntensityLumens_;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Switch between luminous intensity (candela) and equivalent emitted flux (lumens). The stored candela value has no editor cap.");
        }
        ImGui::TextDisabled("Intensity (%s) - uncapped",
            localIntensityLumens_ ? "lm" : "cd");
        Reflection::ExplainTextEntry();
        if (ImGui::Button("Bulb 80 cd")) {
            light.luminousIntensityCandela = 80.0f;
            changed |= recordEditActivity(true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Studio 10k cd")) {
            light.luminousIntensityCandela = 10'000.0f;
            changed |= recordEditActivity(true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Hero 100k cd")) {
            light.luminousIntensityCandela = 100'000.0f;
            changed |= recordEditActivity(true);
        }
        const float lumens = light.type == LightType::Spot
            ? Iridium::spotLumensFromCandela(light.luminousIntensityCandela,
                light.innerConeDegrees, light.outerConeDegrees)
            : Iridium::pointLumensFromCandela(light.luminousIntensityCandela);
        ImGui::Text("Equivalent flux: %.3f lm", lumens);
    }
    changed |= recordEditActivity(
        Reflection::DrawField("Casts shadows", light.castsShadows));
    int shadowQuality = static_cast<int>(light.shadowQuality);
    if (ImGui::Combo("Shadow quality", &shadowQuality,
            "Low\0Medium\0High\0Ultra\0")) {
        light.shadowQuality = static_cast<LightShadowQuality>(shadowQuality);
        changed |= recordEditActivity(true);
    }
    changed |= recordEditActivity(
        Reflection::DrawField("Priority", light.priority));
    if (light.type != LightType::Directional) {
        const float metresPerDisplayUnit = Iridium::metresPerUnit(
            transformSettings_->worldUnit);
        float range = light.rangeMeters / metresPerDisplayUnit;
        const std::string rangeLabel = "Range (" + std::string(
            Iridium::lengthUnitSymbol(transformSettings_->worldUnit)) + ")";
        if (dragPositiveUnbounded(rangeLabel.c_str(), range)) {
            light.rangeMeters = range * metresPerDisplayUnit;
            changed |= recordEditActivity(true);
        }
        float radius = light.sourceRadiusMeters / metresPerDisplayUnit;
        const std::string radiusLabel = "Source radius (" + std::string(
            Iridium::lengthUnitSymbol(transformSettings_->worldUnit)) + ")";
        if (dragPositiveUnbounded(radiusLabel.c_str(), radius)) {
            light.sourceRadiusMeters = radius * metresPerDisplayUnit;
            changed |= recordEditActivity(true);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Controls physically sized contact-hardening: smaller "
                "values make sharper shadows; larger values widen distant penumbrae.");
        }
    }
    if (light.type == LightType::Spot) {
        ImGui::SeparatorText("Spot angles");
        changed |= recordEditActivity(
            Reflection::DrawField("Inner cone (degrees)",
                light.innerConeDegrees, 0.0f, 90.0f));
        changed |= recordEditActivity(
            Reflection::DrawField("Outer cone (degrees)",
                light.outerConeDegrees, 0.0f, 90.0f));
    }
    if (light.type == LightType::Area) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.2f, 1.0f),
            "Area lights are readable for migration but cannot be cooked.");
    }
    if (!changed || !transactionService_) return;

    const LightComponent after = light;
    light = before;
    Iridium::EditorTransaction edit;
    edit.label = "Edit Light";
    edit.coalescingKey = "light/" + std::to_string(entity.index()) +
        ":" + std::to_string(entity.generation()) + "/" +
        std::to_string(changedItemId_);
    edit.coalescingSession = coalescingSessionForLastEdit();
    const auto appendTarget = [&](Entity target) {
        auto* pool = context.registry.findPool<LightComponent>();
        if (!pool || !pool->has(target)) return;
        const LightComponent targetBefore = pool->get(target);
        const LightComponent targetAfter =
            Iridium::applyLightEdit(before, after, targetBefore);
        edit.operations.push_back(
            Iridium::makeEditorValueOperation<LightComponent>(
                "entity/light",
                [&registry = context.registry, target]() -> LightComponent* {
                    auto* targetPool = registry.findPool<LightComponent>();
                    return targetPool && targetPool->has(target)
                        ? &targetPool->get(target) : nullptr;
                }, targetBefore, targetAfter, Iridium::equalLightEdit));
    };
    if (selection_->selected().empty()) appendTarget(entity);
    else for (Entity target : selection_->selected()) appendTarget(target);
    (void)transactionService_->execute(std::move(edit));
}
