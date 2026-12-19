#pragma once

#include "assets/cooker/ImporterRegistry.h"
#include "assets/texture/TextureBc7Encoder.h"
#include "assets/texture/TextureMipGenerator.h"
#include "assets/texture/TextureProduct.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

namespace Iridium {

    // The texture importer's implementation version. Texture products use two
    // codecs: DirectXTex (source decode, BC4/BC5/BC6H and uncompressed
    // conversion) and bc7e (BC7, M7.9.2c, TextureBc7Encoder.h). Both are pinned
    // tool identities in every texture and model CookKey.
    inline constexpr uint32_t kTextureCodecVersion = 20261208;
    // M7.9.2e: kTextureCodecVersion as a pinned tool identity. A glTF model's
    // CookKey is otherwise blind to it (only its embedded views carry the
    // texture importer version), so a mip or encode change would reuse stale
    // model products. The hash is SHA-256 of
    // "iridium.texture.processing;version=<kTextureCodecVersion>"; a
    // TextureProductTests check fails until both are bumped together.
    inline constexpr const char* kTextureProcessingToolId =
        "iridium.texture.processing";
    inline constexpr const char* kTextureProcessingContentHash =
        "b4d6daa7381d5b57b7724e5ea2e9fe80929a7b0ca9887b3db7557e5ff83d0fea";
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
    // M9d D3e: the reader of colour information embedded in a standalone texture
    // (TextureSourceColor.h). A pinned identity that parse() emits only for a
    // texture whose embedded gamut it used, so only those textures get a new
    // CookKey; declaring it re-parses every standalone texture once. The hash is
    // SHA-256 of "iridium.texture.embedded-color;version=1"; bump the version when
    // what is detected or how it is converted changes.
    inline constexpr const char* kTextureEmbeddedColorToolId =
        "iridium.texture.embedded-color";
    inline constexpr const char* kTextureEmbeddedColorContentHash =
        "30011747bf3fd1044e9b8365d5cc15f2a1adbdda4091ddc001489374925110b7";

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

    // M7.9.2: the texture cook as separable jobs, so a caller cooking many
    // textures (glTF embedded views) runs every texture's encode work in one
    // balanced job list. TextureImporter::cook is prepare, every encode job,
    // then finish. The bytes do not depend on how the jobs are split or
    // scheduled.
    struct PreparedTextureEncode {
        // Final mip layout; the payload is sized and filled by the jobs.
        CookedTextureManifest manifest;
        std::vector<FloatRgbaImage> mips;
        TextureCompressionQuality quality = TextureCompressionQuality::Production;
        std::vector<std::byte> payload;
        // An error means preparation failed; nothing else is valid.
        std::vector<CookDiagnostic> diagnostics;
    };

    // One encode job: a whole mip (blockRows == 0), or `blockRows` block rows
    // of a block-compressed mip starting at `firstBlockRow`.
    struct TextureEncodeJob {
        uint32_t mip = 0;
        uint32_t firstBlockRow = 0;
        uint32_t blockRows = 0;
    };

    struct TextureSourceExtent {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t images = 1;
    };

    // The source image's extent from its header, without decoding it.
    [[nodiscard]] std::optional<TextureSourceExtent> probeTextureSourceExtent(
        const std::filesystem::path& relativePath,
        std::span<const std::byte> sourceBytes);
    // M7.9.2d: TextureImporter::parse without its document. The decoded
    // source as float RGBA images (the source's own mips, base first), or
    // the errors parse() would report. Conversion runs as row bands on the
    // calling thread's task system when it has one.
    struct DecodedTextureSource {
        std::vector<FloatRgbaImage> images;
        std::vector<CookDiagnostic> diagnostics;
    };
    [[nodiscard]] DecodedTextureSource decodeTextureSource(
        const ImportSource& input, const NormalizedImportSettings& settings);

    // Semantic mip processing and the payload layout.
    [[nodiscard]] PreparedTextureEncode prepareTextureEncode(
        const ParsedSourceAsset& source,
        const NormalizedImportSettings& settings,
        std::stop_token stopToken = {});
    // The same from decoded images, which it consumes; a caller that decodes
    // and cooks in one process skips the parsed document (M7.9.2d). A view
    // with paired-normal roughness variance (M7.9.2f) needs the decoded
    // normal image (level 0) as `pairedNormal`.
    // `imagesGamut` is the gamut the images are already in when no gamut setting
    // converts them (a standalone texture whose embedded gamut parse() applied).
    [[nodiscard]] PreparedTextureEncode prepareTextureEncode(
        std::vector<FloatRgbaImage>&& images,
        const NormalizedImportSettings& settings,
        std::stop_token stopToken = {},
        const FloatRgbaImage* pairedNormal = nullptr,
        TextureColorGamut imagesGamut = TextureColorGamut::Rec709);
    // With splitMips, block-compressed mips above one strip become strips of
    // whole block rows; otherwise one job per mip.
    [[nodiscard]] std::vector<TextureEncodeJob> textureEncodeJobs(
        const PreparedTextureEncode& prepared, bool splitMips);
    // Distinct jobs of one prepared texture may run concurrently. Throws.
    void runTextureEncodeJob(PreparedTextureEncode& prepared,
        const TextureEncodeJob& job);
    [[nodiscard]] CookProduct finishTextureEncode(PreparedTextureEncode&& prepared);

} // namespace Iridium
