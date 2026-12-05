#pragma once

#include "assets/cooker/ImporterRegistry.h"

namespace Iridium {

    inline constexpr uint32_t kDirectXTexCodecVersion = 20260508;
    inline constexpr const char* kDirectXTexCodecId =
        "microsoft.directxtex.cpu.4feb3e11a020f35b796fc769a74216a555d4f5ef";
    // Identity of the codec build, part of every texture and model CookKey.
    // DirectXTex compiles with /fp:fast, so its BC bytes depend on how it is
    // optimized; cmake/IridiumDependencies.cmake builds it with the Release
    // flags in every configuration (M7.9.1d). The hash is SHA-256 of
    // "<kDirectXTexCodecId>;build=msvc-x64-o2-ob2-ndebug-fpfast-all-configs";
    // change the build tag whenever those flags change. It retires entries
    // that /Od Debug builds encoded under the previous identity.
    inline constexpr const char*
        kDirectXTexCodecContentHash =
            "14a0e5188a89b08b5d2e7cefcfc75ccfa29e82474d9065bf3db3ebf641c17ac9";

    // Production Windows texture importer. Source decoding and canonical float
    // extraction happen in parse(); semantic mip processing and block compression
    // happen in cook(). No renderer or Vulkan type crosses this boundary.
    class TextureImporter final : public AssetImporter {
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
