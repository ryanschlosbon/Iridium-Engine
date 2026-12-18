#include "editor/panels/windows/TextureColorSpaceEditor.h"
#include "editor/panels/windows/AssetSettingsControls.h"

#include <string>

#include <imgui.h>

namespace TextureColorSpaceEditor {

    namespace {

        using AssetSettingsControls::itemTooltip;

        constexpr const char* SettingsKey = "texture_color_spaces";

        struct Choice {
            const char* label;
            const char* value;
        };
        constexpr Choice ModelChoices[] = {
            { "sRGB (glTF default)", "srgb" },
            { "From file", "from-file" },
            { "Display P3", "display-p3" },
            { "Rec.2020", "rec2020" },
            { "ACEScg", "acescg" },
        };
        constexpr Choice StandaloneChoices[] = {
            { "From file (default)", "from-file" },
            { "sRGB / Rec.709", "rec709" },
            { "Display P3", "display-p3" },
            { "Rec.2020", "rec2020" },
            { "ACEScg", "acescg" },
        };

        template <size_t Count>
        bool combo(const char* label, const Choice (&choices)[Count], std::string& value) {
            size_t current = 0;
            for (size_t index = 0; index < Count; ++index) {
                if (value == choices[index].value) current = index;
            }
            bool changed = false;
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::BeginCombo(label, choices[current].label)) {
                for (size_t index = 0; index < Count; ++index) {
                    if (ImGui::Selectable(choices[index].label, index == current) &&
                        index != current) {
                        value = choices[index].value;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            return changed;
        }

    } // namespace

    bool isTarget(std::string_view assetType) noexcept {
        return assetType == "iridium.texture";
    }

    bool draw(nlohmann::json& settings, const Iridium::AssetCatalogRecord& target) {
        const std::string guid = target.guid.toString();
        std::string value = "srgb";
        if (const auto spaces = settings.find(SettingsKey);
            spaces != settings.end() && spaces->is_object()) {
            if (const auto found = spaces->find(guid);
                found != spaces->end() && found->is_string())
                value = found->get<std::string>();
        }
        ImGui::SeparatorText("Texture colour space");
        ImGui::TextWrapped("Image: %s", target.displayName.c_str());
        const bool changed = combo("Colour space", ModelChoices, value);
        itemTooltip(
            "How this image's colour is read when it is used as a colour texture. glTF reads "
            "every colour image as sRGB and ignores colour information inside the file. "
            "\"From file\" uses what the image declares (a PNG cICP or ICC chunk, or a JPEG "
            "ICC profile). The named spaces apply whatever the file says.");
        ImGui::TextDisabled(
            "Base colour and emissive keep the full gamut. Other colour inputs are converted "
            "to Rec.709.");
        ImGui::TextDisabled(
            "If the file declares a wider gamut than sRGB, the import log says so.");
        if (changed) {
            if (!settings.contains(SettingsKey) || !settings[SettingsKey].is_object())
                settings[SettingsKey] = nlohmann::json::object();
            // The default is stored as absence, which keeps the model's cook key.
            if (value == "srgb") settings[SettingsKey].erase(guid);
            else settings[SettingsKey][guid] = value;
            if (settings[SettingsKey].empty()) settings.erase(SettingsKey);
        }
        return changed;
    }

    bool drawStandalone(nlohmann::json& settings) {
        if (settings.value("semantic", std::string("color")) != "color") return false;
        // No setting: the file's own colour information decides. Turned off: sRGB.
        std::string value = settings.value("use_embedded_color", true) ? "from-file"
            : "rec709";
        if (const auto gamut = settings.find("color_gamut");
            gamut != settings.end() && gamut->is_object())
            value = gamut->value("source", std::string("rec709"));
        // A custom matrix (set outside the editor) is shown, not edited.
        if (value == "custom") {
            ImGui::TextDisabled("Colour gamut: custom matrix (edit the settings file to change it)");
            return false;
        }
        const bool changed = combo("Colour gamut", StandaloneChoices, value);
        itemTooltip(
            "The gamut this texture's colour is authored in. \"From file\" uses what the "
            "image declares (a PNG cICP or ICC chunk, or a JPEG ICC profile) and sRGB when it "
            "declares nothing. A wider gamut than sRGB is kept: the texture is stored in "
            "ACEScg.");
        if (changed) {
            settings.erase("color_gamut");
            settings.erase("use_embedded_color");
            if (value == "rec709") settings["use_embedded_color"] = false;
            else if (value != "from-file")
                settings["color_gamut"] = { { "source", value }, { "storage", "acescg" } };
        }
        return changed;
    }

} // namespace TextureColorSpaceEditor
