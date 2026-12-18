#pragma once

#include "assets/cooker/CookTypes.h"
#include "core/types/TextureTypes.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace Iridium {

    inline constexpr uint32_t kCookedTextureSchemaVersion = 1;
    inline constexpr uint32_t kCookedTextureManifestSection = 0x54584d31; // TXM1
    inline constexpr uint32_t kCookedTexturePayloadSection = 0x54585031;  // TXP1
    inline constexpr uint32_t
        kEditorPreviewTextureMaxDimension = 512;

    enum class TextureSemantic : uint8_t {
        Color,
        Normal,
        Scalar,
        HdrColor,
        Data,
    };

    enum class TextureCompressionQuality : uint8_t {
        Preview,
        Iteration,
        Production,
    };

    enum class TextureMipPolicy : uint8_t {
        FullChain,
        PreserveSource,
        None,
    };

    enum class TextureAlphaMode : uint8_t {
        Opaque,
        Straight,
        Coverage,
    };

    // M7.9.2f (C2): specular anti-aliasing baked into a roughness texture.
    // Each mip below the base adds the variance of the normal map's normals
    // beneath its texel to GGX alpha squared, so distant bumpy surfaces
    // widen their highlight instead of sparkling. The roughness lives in
    // the green channel (glTF metallic-roughness and clearcoat roughness).
    enum class TextureRoughnessVarianceSource : uint8_t {
        None,
        // The view's source is a roughness texture; the paired normal image
        // is decoded alongside it (normal_source_sha256 names it).
        PairedNormal,
        // The view's source is the normal image itself. The roughness is
        // the constant factor (green), with metallic and the rest at one.
        GeneratedFromNormal,
    };

    struct TextureRoughnessVarianceSettings {
        TextureRoughnessVarianceSource source =
            TextureRoughnessVarianceSource::None;
        // The material's roughness factor, baked into the texture (the
        // material then uses a factor of one).
        float roughnessFactor = 1.0f;
        // The normal map's scale (glTF normalTexture.scale).
        float normalScale = 1.0f;
        // Multiplies the added variance; 0 leaves the roughness unchanged.
        float strength = 1.0f;
        // SHA-256 of the paired normal image's bytes (PairedNormal only).
        std::string normalSourceSha256;

        bool operator==(const TextureRoughnessVarianceSettings&) const = default;
    };

    // M9d D3: the colour gamut (primaries and white point) a colour texture's
    // RGB is in. Without a tag an image is Rec.709 (the sRGB primaries).
    enum class TextureColorGamut : uint8_t {
        Rec709,
        DisplayP3,   // P3 primaries, D65 white
        Rec2020,
        AcesCg,      // AP1 primaries, ACES white
        // Any other RGB space, given by its matrix (an ICC matrix profile).
        Custom,
    };

    struct TextureGamutSettings {
        // What the source image's RGB means.
        TextureColorGamut source = TextureColorGamut::Rec709;
        // Custom only: linear source RGB to CIE XYZ relative to the D50 white (the
        // colorant columns of an ICC matrix profile), row-major.
        std::array<float, 9> sourceToXyzD50{};
        // How the source is encoded, for an sRGB-view texture: 0 is the sRGB curve
        // (the default), any other value a pure gamma (2.2 for Adobe RGB, 1 for
        // linear). The cooked texture always uses the sRGB curve.
        float sourceGamma = 0.0f;
        // What the cooked texels are in. Rec.709 clips colours outside it. ACEScg
        // holds every gamut above without clipping, and the material that samples
        // the texture skips its Rec.709 matrix for it.
        TextureColorGamut storage = TextureColorGamut::Rec709;

        [[nodiscard]] bool isDefault() const noexcept {
            return source == TextureColorGamut::Rec709 &&
                storage == TextureColorGamut::Rec709 && sourceGamma == 0.0f;
        }
        bool operator==(const TextureGamutSettings&) const = default;
    };

    struct TextureImportSettings {
        TextureSemantic semantic = TextureSemantic::Color;
        TextureCompressionQuality quality = TextureCompressionQuality::Iteration;
        TextureMipPolicy mipPolicy = TextureMipPolicy::FullChain;
        TextureAlphaMode alphaMode = TextureAlphaMode::Opaque;
        TextureViewColorSpace viewColorSpace = TextureViewColorSpace::sRGB;
        float alphaCoverageThreshold = 0.5f;
        bool flipGreen = false;
        bool reconstructNormalZ = true;
        TextureRoughnessVarianceSettings roughnessVariance;
        // M9d D3: colour textures only. The default leaves the cook unchanged.
        TextureGamutSettings gamut;
        // M9d D3e, standalone textures only: when no gamut is set above, use the one
        // the file declares (TextureSourceColor.h). False reads the file as sRGB
        // whatever it declares. Images inside a model never look at this: the
        // model's import settings decide for them.
        bool useEmbeddedColor = true;

        bool operator==(const TextureImportSettings&) const = default;
    };

    struct CookedTextureMip {
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t byteOffset = 0;
        uint64_t byteSize = 0;

        auto operator<=>(const CookedTextureMip&) const = default;
    };

    struct CookedTextureManifest {
        uint32_t schemaVersion = kCookedTextureSchemaVersion;
        uint32_t width = 0;
        uint32_t height = 0;
        TextureFormat storageFormat = TextureFormat::RGBA8_UNorm;
        TextureViewColorSpace viewColorSpace = TextureViewColorSpace::Linear;
        TextureSemantic semantic = TextureSemantic::Data;
        TextureCompressionQuality quality = TextureCompressionQuality::Iteration;
        TextureAlphaMode alphaMode = TextureAlphaMode::Opaque;
        std::string codecId;
        uint32_t codecVersion = 0;
        std::vector<CookedTextureMip> mips;
        // M9d D3: the gamut the stored colour texels are in: Rec.709, or ACEScg for
        // a wide-gamut source. Written to the manifest only when it is ACEScg.
        TextureColorGamut colorGamut = TextureColorGamut::Rec709;

        auto operator<=>(const CookedTextureManifest&) const = default;
    };

    struct TextureSettingsResult {
        std::optional<TextureImportSettings> settings;
        std::vector<std::byte> canonicalBytes;
        std::vector<CookDiagnostic> diagnostics;

        [[nodiscard]] bool valid() const noexcept {
            return settings.has_value() && !hasCookErrors(diagnostics);
        }
    };

    [[nodiscard]] TextureSettingsResult canonicalizeTextureSettings(
        const nlohmann::json& source);
    // The setting name of a gamut ("rec709", "display-p3", "rec2020", "acescg",
    // "custom"), and its inverse.
    [[nodiscard]] std::string_view textureColorGamutName(TextureColorGamut gamut) noexcept;
    [[nodiscard]] std::optional<TextureColorGamut> parseTextureColorGamut(
        std::string_view name) noexcept;
    [[nodiscard]] TextureFormat selectTextureProductFormat(
        const TextureImportSettings& settings) noexcept;
    [[nodiscard]] std::vector<std::byte> serializeTextureManifest(
        const CookedTextureManifest& manifest);
    [[nodiscard]] std::optional<CookedTextureManifest> readTextureManifest(
        std::span<const std::byte> bytes,
        std::vector<CookDiagnostic>& diagnostics);
    [[nodiscard]] std::vector<CookDiagnostic> validateTextureProduct(
        const CookedTextureManifest& manifest, uint64_t payloadSize);
    [[nodiscard]] CookProduct makeCookedTextureProduct(
        const CookedTextureManifest& manifest,
        std::span<const std::byte> payload);

} // namespace Iridium
