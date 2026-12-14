#pragma once

#include "assets/AssetCatalog.h"

#include <nlohmann/json.hpp>

// Model import settings for M7.9.2f (C2) specular anti-aliasing: normal-map
// variance folded into roughness mips at cook time. Off by default; the model
// entry and each material's override live under "specular_antialiasing" in the
// model's import settings. Changes need Apply and reimport (a texture recook).
namespace SpecularAntialiasingEditor {

    // Draws the model-wide control and, when materialTarget is a material
    // subasset, that material's override. Returns true when settings changed.
    bool draw(nlohmann::json& settings,
        const Iridium::AssetCatalogRecord* materialTarget);

} // namespace SpecularAntialiasingEditor
