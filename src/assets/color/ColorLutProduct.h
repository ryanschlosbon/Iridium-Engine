#pragma once

// M9c C5c: the cooked form of an authored look LUT (iridium.color-lut): one section,
// a fixed header (size, ACEScct domain) then size^3 RGB float32 nodes, red fastest.
// The .cube importer writes it; ColorLutPreparationService reads it at run time.

#include "assets/cooker/CookTypes.h"
#include "assets/cooker/CookedArtifact.h"
#include "renderer/color/ColorLut.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace Iridium {

    inline constexpr std::string_view kColorLutAssetType = "iridium.color-lut";
    inline constexpr uint32_t kCookedColorLutSchemaVersion = 1;
    inline constexpr uint32_t kCookedColorLutSection = 0x434c5431;   // CLT1

    [[nodiscard]] CookProduct makeCookedColorLutProduct(const Color::ColorLut& lut);

    struct CookedColorLutReadResult {
        std::optional<Color::ColorLut> lut;
        std::vector<CookDiagnostic> diagnostics;
        [[nodiscard]] bool valid() const noexcept {
            return lut.has_value() && !hasCookErrors(diagnostics);
        }
    };

    [[nodiscard]] CookedColorLutReadResult readCookedColorLutProduct(
        const CookedArtifact& artifact);

} // namespace Iridium
