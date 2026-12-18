#pragma once

// M9d D3: which colour space a glTF image's colour is read in.
//
// glTF 2.0 says colour information embedded in an image must be ignored: colour
// textures are sRGB. A model's import settings can override that per image:
//
//   "texture_color_spaces": { "<image GUID>": "display-p3" | "rec2020" | "acescg"
//                                             | "from-file" | "srgb" }
//
// "from-file" uses what the image itself declares (TextureSourceColor.h). Absent or
// "srgb" is the glTF behaviour, and such entries are dropped when the settings are
// normalised, so models without an override keep their cook keys.

#include "assets/cooker/CookTypes.h"
#include "assets/texture/TextureProduct.h"
#include "core/types/AssetGuid.h"
#include "material/SourceMaterial.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace Iridium::gltf_import {

    // Validated copy of `texture_color_spaces` holding only the entries that change
    // something, or nothing when none do. Unusable entries are dropped with warnings.
    [[nodiscard]] std::optional<nlohmann::json> normalizeTextureColorSpaces(
        const nlohmann::json& value, std::vector<CookDiagnostic>& diagnostics);

    // The colour-gamut settings for one sRGB colour use of an image, from the model's
    // normalised settings. The default (no conversion) unless the image has an
    // override. When the image declares a wide gamut that is being ignored, an Info
    // diagnostic says so, once per image (`reported` records which).
    [[nodiscard]] TextureGamutSettings imageColorGamut(
        const nlohmann::json& modelSettings, const AssetGuid& imageGuid,
        std::span<const std::byte> imageBytes, SourceTextureSemantic semantic,
        std::string_view imageKey, std::vector<AssetGuid>& reported,
        std::vector<CookDiagnostic>& diagnostics);

    // The `color_gamut` block of texture-view settings for non-default settings.
    [[nodiscard]] nlohmann::json textureGamutSettingsJson(const TextureGamutSettings& gamut);

} // namespace Iridium::gltf_import
