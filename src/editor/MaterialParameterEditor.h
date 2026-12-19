#pragma once
#include <algorithm>
#include "material/MaterialAuthoringPatch.h"
#include "material/MaterialEmission.h"
#include <imgui.h>

namespace Iridium {
    // Shared drawer for Asset Details and future viewer/graph output controls.
    // This edits a sparse document, never a loaded renderer object directly.
    inline bool drawMaterialParameterEditor(nlohmann::json& settings,
        const std::string& guid, const nlohmann::json& inherited) {
        using Json = nlohmann::json;
        Json patch = settings.value("material_overrides", Json::object()).value(
            guid, Json{{"schema_version", 1}, {"values", Json::object()}});
        Json& values = patch["values"];
        bool changed = false;
        ImGui::SeparatorText("Material parameters (shared asset)");
        ImGui::TextWrapped("Overrides survive reimport. Unchecked fields inherit the source. "
            "Apply updates all users of this material, including material-slot overrides referencing it.");
        // M9d D4: emission from a temperature. The mode is drawn as a choice, and the
        // temperature and emissivity only while it is on.
        constexpr std::string_view emissionPrefix =
            "/extensions/IRIDIUM_materials_emission_temperature/";
        const std::string emissionModePath = std::string(emissionPrefix) + "mode";
        const std::string emissionTemperaturePath = std::string(emissionPrefix) + "temperature";
        const std::string emissionEmissivityPath = std::string(emissionPrefix) + "emissivity";
        const auto emissionValue = [&](const std::string& path, float fallback) {
            return values.value(path, inherited.value(path, Json(fallback))).template get<float>();
        };
        for (const auto& field : materialAuthoringFields) {
            const std::string_view fieldPath(field.path);
            if (fieldPath.starts_with(emissionPrefix)) {
                const int mode = static_cast<int>(emissionValue(emissionModePath, 0.0f));
                if (fieldPath != emissionModePath && mode == 0) continue;
                if (fieldPath == emissionEmissivityPath && mode != 2) continue;
                ImGui::PushID(field.path);
                const Json source = inherited.value(field.path, Json(field.defaultValue));
                bool overridden = values.contains(field.path);
                if (ImGui::Checkbox("##override", &overridden)) {
                    if (overridden) values[field.path] = source;
                    else values.erase(field.path);
                    changed = true;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Override this field; uncheck to reset to imported value");
                ImGui::SameLine();
                ImGui::BeginDisabled(!overridden);
                float value = values.value(field.path, source).template get<float>();
                if (fieldPath == emissionModePath) {
                    // Physical leads (owner, M9d gate 3). The stored mode keeps its
                    // values: 1 colour only, 2 physical.
                    constexpr int ModeOfChoice[] = { 0, 2, 1 };
                    const int stored = std::clamp(static_cast<int>(value), 0, 2);
                    int choice = stored == 0 ? 0 : stored == 2 ? 1 : 2;
                    if (ImGui::Combo(field.label, &choice,
                            "Off (as imported)\0Physical\0Colour only\0")) {
                        values[field.path] = static_cast<float>(ModeOfChoice[choice]);
                        changed = true;
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Gives the glow the colour of a body at a temperature.\n"
                            "Physical: also takes the brightness from the temperature, times\n"
                            "the emissivity, on the same scale as lights (glowing metal,\n"
                            "filaments, lava).\n"
                            "Colour only: keeps the imported brightness and changes the hue\n"
                            "(lamps, screens, signs).\n"
                            "The emissive texture acts as a mask in both.");
                }
                else if (fieldPath == emissionTemperaturePath) {
                    if (ImGui::SliderFloat(field.label, &value, field.minimum, field.maximum,
                            "%.0f", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
                        values[field.path] = value;
                        changed = true;
                    }
                }
                else if (ImGui::SliderFloat(field.label, &value, field.minimum, field.maximum,
                        "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
                    values[field.path] = value;
                    changed = true;
                }
                ImGui::EndDisabled();
                if (fieldPath == emissionTemperaturePath && mode == 2) {
                    const ResolvedTemperatureEmission resolved = resolveTemperatureEmission(
                        { MaterialEmissionMode::TemperaturePhysical,
                            emissionValue(emissionTemperaturePath, 6500.0f),
                            emissionValue(emissionEmissivityPath, 1.0f) },
                        glm::vec3(0.0f), 0.0f, Color::DefaultObserver);
                    if (resolved.limited)
                        ImGui::TextDisabled("%.3g nits asked for; limited to %.3g nits (renderer range)",
                            resolved.requestedNits,
                            MaximumSceneEmissionLuminance / EmissionNitsToScene);
                    else ImGui::TextDisabled("%.3g nits", resolved.requestedNits);
                }
                ImGui::PopID();
                continue;
            }
            const bool specGloss = inherited.contains("/extensions/KHR_materials_pbrSpecularGlossiness/diffuseFactor");
            if (std::string_view(field.path).starts_with("/extensions/KHR_materials_pbrSpecularGlossiness/") && !specGloss) continue;
            if (std::string_view(field.path).starts_with("/pbrMetallicRoughness/") && specGloss) continue;
            const bool textureScalar = std::string_view(field.path).starts_with("/normalTexture") ||
                std::string_view(field.path).starts_with("/occlusionTexture");
            if (textureScalar && !inherited.contains(field.path)) continue;
            ImGui::PushID(field.path);
            Json fallback = field.components == 1 ? Json(field.defaultValue) : Json::array();
            if (field.components > 1)
                for (unsigned i = 0; i < field.components; ++i) fallback.push_back(field.defaultValue);
            const Json source = inherited.value(field.path, fallback);
            const bool infinite = source == "infinity";
            bool overridden = values.contains(field.path);
            if (ImGui::Checkbox("##override", &overridden)) {
                if (overridden) values[field.path] = infinite ? fallback : source;
                else values.erase(field.path);
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Override this field; uncheck to reset to imported value");
            ImGui::SameLine();
            const Json effective = values.value(field.path, infinite ? fallback : source);
            float v[4]{};
            for (unsigned i = 0; i < field.components; ++i)
                v[i] = field.components == 1 ? effective.get<float>() : effective.at(i).get<float>();
            ImGui::BeginDisabled(!overridden);
            bool edited = field.components == 4 ? ImGui::ColorEdit4(field.label, v, ImGuiColorEditFlags_Float) :
                field.components == 3 ? ImGui::ColorEdit3(field.label, v, ImGuiColorEditFlags_Float) :
                ImGui::DragFloat(field.label, v, .01f, field.minimum, field.maximum, "%.4g", ImGuiSliderFlags_AlwaysClamp);
            ImGui::EndDisabled();
            if (!overridden && infinite) ImGui::TextDisabled("Inherited: infinite (no distance attenuation)");
            if (edited) {
                Json value = field.components == 1 ? Json(v[0]) : Json::array();
                if (field.components > 1)
                    for (unsigned i = 0; i < field.components; ++i) value.push_back(v[i]);
                values[field.path] = std::move(value);
                changed = true;
            }
            ImGui::PopID();
        }
        for (const char* path : {"/alphaMode", "/doubleSided"}) {
            ImGui::PushID(path);
            bool overridden = values.contains(path);
            const Json source = inherited.value(path, std::string_view(path) == "/alphaMode" ? Json("OPAQUE") : Json(false));
            if (ImGui::Checkbox("##override", &overridden)) {
                if (overridden) values[path] = source; else values.erase(path);
                changed = true;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!overridden);
            if (std::string_view(path) == "/doubleSided") {
                bool v = values.value(path, source).get<bool>();
                if (ImGui::Checkbox("Double sided", &v)) { values[path] = v; changed = true; }
            } else {
                const std::string mode = values.value(path, source).get<std::string>();
                int v = mode == "BLEND" ? 2 : mode == "MASK" ? 1 : 0;
                if (ImGui::Combo("Coverage", &v, "Opaque\0Alpha clip\0Blend\0")) {
                    values[path] = v == 2 ? "BLEND" : v == 1 ? "MASK" : "OPAQUE";
                    changed = true;
                }
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        if (ImGui::Button("Reset all material parameters to source")) { values.clear(); changed = true; }
        if (changed) {
            if (!settings.contains("material_overrides")) settings["material_overrides"] = Json::object();
            if (values.empty()) settings["material_overrides"].erase(guid);
            else settings["material_overrides"][guid] = std::move(patch);
            if (settings["material_overrides"].empty()) settings.erase("material_overrides");
        }
        return changed;
    }
}
