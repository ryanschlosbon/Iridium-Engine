#pragma once

#include "assets/AssetCatalog.h"

#include <string_view>

#include <nlohmann/json.hpp>

// M9d D3: the colour space a model's image is read in, stored per image GUID under
// "texture_color_spaces" in the model's import settings. glTF reads every colour
// image as sRGB and says embedded colour information is ignored, so that is the
// default; "From file" uses what the image declares. Changes need Apply and reimport.
namespace TextureColorSpaceEditor {

    // True for an image subasset of a model.
    [[nodiscard]] bool isTarget(std::string_view assetType) noexcept;

    // Draws the choice for `target`. Returns true when settings changed.
    bool draw(nlohmann::json& settings, const Iridium::AssetCatalogRecord& target);

    // The colour gamut of a standalone colour texture ("color_gamut" in its own
    // settings). Returns true when settings changed.
    bool drawStandalone(nlohmann::json& settings);

} // namespace TextureColorSpaceEditor
