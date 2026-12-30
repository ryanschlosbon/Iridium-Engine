#pragma once

#include "assets/AssetCatalog.h"

#include <nlohmann/json.hpp>

namespace Iridium {
    struct AssetThumbnailSourceDetail;
    struct CompiledTransparencyPolicy;
}

// Import settings controls for the asset browser's details pane, per importer:
// glTF models (and the material parameters, transparency policy and specular
// anti-aliasing of their subassets), DirectXTex textures, HDRI environments
// and the text fixture. Edits a settings draft; the panel owns history,
// Apply and reimport.
namespace AssetImportSettingsEditor {

    // Draws record's importer settings into settings. detail is the source's
    // cooked detail (material source values); cookedTransparencyPolicy is
    // record's cooked policy when known. Returns true when settings changed.
    bool draw(nlohmann::json& settings,
        const Iridium::AssetCatalogRecord& record,
        const Iridium::AssetThumbnailSourceDetail& detail,
        const Iridium::CompiledTransparencyPolicy* cookedTransparencyPolicy);

    // M8.0: when record's sidecar uses an older importer than the registered
    // current one, explains it and draws "Upgrade importer" (disabled unless
    // enabled). Returns true when the button was pressed.
    bool drawImporterUpgrade(const Iridium::AssetCatalogRecord& record,
        bool enabled);

} // namespace AssetImportSettingsEditor
