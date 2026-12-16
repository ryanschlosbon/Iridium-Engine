#pragma once

// M9c C5d: built-in look presets. A look is a starting point: applying one replaces
// a grade's values, and every control stays editable afterward. Looks are authored
// for the scene-referred grade (before the output operator), so they hold on SDR and
// HDR alike and on every operator; "Filmic contrast" gives Iridium Neutral or AgX
// the punchier, tone-mapped feel of ACES 2 without changing the operator.

#include "renderer/color/ColorGrade.h"

#include <span>
#include <string_view>

namespace Iridium::Color {

    struct ColorLook {
        std::string_view name;
        std::string_view description;
        ColorGrade grade;
    };

    // The first look is "None" (the identity grade).
    [[nodiscard]] std::span<const ColorLook> builtInLooks() noexcept;

} // namespace Iridium::Color
