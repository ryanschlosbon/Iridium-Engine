#include "editor/panels/windows/SpecularAntialiasingEditor.h"

#include <string>

#include <imgui.h>

namespace SpecularAntialiasingEditor {

    namespace {

        constexpr float kMaximumStrength = 4.0f;

        // Enabled checkbox and strength slider for one entry; true when changed.
        bool drawEntry(nlohmann::json& entry, bool fallbackEnabled) {
            bool changed = false;
            bool enabled = entry.value("enabled", fallbackEnabled);
            if (ImGui::Checkbox("Enabled", &enabled)) {
                entry["enabled"] = enabled;
                changed = true;
            }
            float strength = entry.value("strength", 1.0f);
            ImGui::BeginDisabled(!enabled);
            if (ImGui::SliderFloat("Strength", &strength, 0.0f, kMaximumStrength, "%.2f",
                    ImGuiSliderFlags_AlwaysClamp)) {
                entry["strength"] = strength;
                changed = true;
            }
            ImGui::EndDisabled();
            return changed;
        }

    } // namespace

    bool draw(nlohmann::json& settings, const Iridium::AssetCatalogRecord* materialTarget) {
        nlohmann::json section = settings.contains("specular_antialiasing") &&
            settings["specular_antialiasing"].is_object()
            ? settings["specular_antialiasing"] : nlohmann::json::object();
        bool changed = false;

        ImGui::SeparatorText("Specular anti-aliasing (normal variance to roughness)");
        ImGui::TextWrapped("Folds normal-map detail lost in mips into roughness at cook time. "
            "Off by default: on the current reference content it moved images further "
            "from a supersampled ground truth. Changes require Apply and reimport.");
        ImGui::PushID("specular_antialiasing_model");
        ImGui::TextUnformatted("Model");
        changed |= drawEntry(section, false);
        ImGui::PopID();
        const bool modelEnabled = section.value("enabled", false);

        if (materialTarget && materialTarget->assetType == "iridium.material") {
            const std::string guid = materialTarget->guid.toString();
            if (!section.contains("materials") || !section["materials"].is_object())
                section["materials"] = nlohmann::json::object();
            nlohmann::json& materials = section["materials"];
            bool overridden = materials.contains(guid) && materials[guid].is_object();
            ImGui::PushID("specular_antialiasing_material");
            ImGui::Text("Material: %s", materialTarget->displayName.c_str());
            if (ImGui::Checkbox("Override model setting", &overridden)) {
                if (overridden) {
                    materials[guid] = { { "enabled", !modelEnabled },
                        { "strength", section.value("strength", 1.0f) } };
                } else {
                    materials.erase(guid);
                }
                changed = true;
            }
            if (overridden) changed |= drawEntry(materials[guid], modelEnabled);
            ImGui::PopID();
            if (materials.empty()) section.erase("materials");
        }

        // An entry equal to the default is removed so the cook key stays as before.
        if (section.contains("enabled") && !section["enabled"].get<bool>() &&
            !section.contains("materials")) {
            section.erase("enabled");
            section.erase("strength");
        }
        if (changed) {
            if (section.empty()) settings.erase("specular_antialiasing");
            else settings["specular_antialiasing"] = std::move(section);
        }
        return changed;
    }

} // namespace SpecularAntialiasingEditor
