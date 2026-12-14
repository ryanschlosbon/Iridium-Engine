#pragma once

#include "assets/cooker/CookTypes.h"
#include "core/types/TextureTypes.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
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
