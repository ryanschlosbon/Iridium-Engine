#pragma once

#include <cstddef>
#include <span>

#include <nlohmann/json.hpp>

// Small ImGui controls shared by the asset browser's settings editors: a
// checkbox and a combo bound to a JSON settings key, and a wrapped tooltip.
namespace AssetSettingsControls {

    // Checkbox for settings[key] (fallback when absent); true when changed.
    bool jsonBoolControl(
        const char* label,
        nlohmann::json& settings,
        const char* key,
        bool fallback);

    // Combo showing labels and storing the matching entry of values in
    // settings[key] (values[fallbackIndex] when absent); true when changed.
    bool jsonStringControl(
        const char* label,
        nlohmann::json& settings,
        const char* key,
        std::span<const char* const> labels,
        std::span<const char* const> values,
        size_t fallbackIndex = 0);

    // Wrapped tooltip for the last item while it is hovered.
    void itemTooltip(const char* text);

} // namespace AssetSettingsControls
