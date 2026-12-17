#pragma once

#include "assets/cooker/ImporterRegistry.h"

namespace Iridium {

    // M9c C5c: imports an Adobe / Resolve .cube file as an iridium.color-lut asset (a
    // look LUT applied ACEScct in and out inside a grade; see ColorLut.h). Settings:
    // { "input_space": "acescct" } (the only space so far; the field keeps room for
    // camera-log look LUTs later without a settings migration).
    class CubeLutImporter final : public AssetImporter {
    public:
        [[nodiscard]] const ImporterDescriptor& descriptor() const noexcept override;
        [[nodiscard]] ImportProbeResult probe(
            const std::filesystem::path& relativePath,
            std::span<const std::byte> sourceBytes) const override;
        [[nodiscard]] NormalizedImportSettings normalizeSettings(
            uint32_t sourceSchemaVersion, const nlohmann::json& settings,
            bool strict) const override;
        [[nodiscard]] ParsedSourceAsset parse(
            const ImportSource& source,
            const NormalizedImportSettings& settings) const override;
        [[nodiscard]] CookProduct cook(
            const ParsedSourceAsset& source,
            const NormalizedImportSettings& settings,
            const CookTarget& target,
            const AssetCookContext& context,
            std::stop_token stopToken = {}) const override;
    };

} // namespace Iridium
