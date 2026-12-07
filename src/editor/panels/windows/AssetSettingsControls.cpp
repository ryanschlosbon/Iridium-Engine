#include "editor/panels/windows/AssetSettingsControls.h"

#include <string>

#include <imgui.h>

namespace AssetSettingsControls {

    bool jsonBoolControl(
        const char* label,
        nlohmann::json& settings,
        const char* key,
        bool fallback) {
        bool value =
            settings.value(key, fallback);
        if (!ImGui::Checkbox(label, &value)) {
            return false;
        }
        settings[key] = value;
        return true;
    }

    bool jsonStringControl(
        const char* label,
        nlohmann::json& settings,
        const char* key,
        std::span<const char* const> labels,
        std::span<const char* const> values,
        size_t fallbackIndex) {
        const std::string current =
            settings.value(
                key,
                std::string(
                    values[fallbackIndex]));
        int selected =
            static_cast<int>(fallbackIndex);
        for (size_t index = 0;
            index < values.size(); ++index) {
            if (current == values[index]) {
                selected =
                    static_cast<int>(index);
                break;
            }
        }
        if (!ImGui::Combo(label, &selected,
                labels.data(),
                static_cast<int>(
                    labels.size()))) {
            return false;
        }
        settings[key] = values[
            static_cast<size_t>(selected)];
        return true;
    }

    void itemTooltip(const char* text) {
        if (!ImGui::IsItemHovered()) return;
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }

} // namespace AssetSettingsControls
