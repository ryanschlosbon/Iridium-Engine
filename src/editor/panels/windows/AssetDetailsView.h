#pragma once

#include "assets/AssetBrowserModel.h"

namespace Iridium {
    class AssetManager;
    struct AssetThumbnailSourceDetail;
    struct AssetThumbnailTransparencyDetail;
}

// Read-only sections of the asset browser's details pane. The panel owns the
// selection, the cached source detail, the settings draft and reimport.
namespace AssetDetailsView {

    // Preview thumbnail, name, GUID, source path and key, importer, tags,
    // runtime state and diagnostics.
    void drawSummary(const Iridium::AssetBrowserItem& item,
        Iridium::AssetManager* assetManager);

    // The live imported model: state, revision, active and pending cook.
    void drawRuntime(const Iridium::RuntimeAssetSnapshot& runtime);

    // The cooked transparency result: requested and resolved class, quality,
    // route, topology and any compatibility fallback.
    void drawCookedTransparency(
        const Iridium::AssetThumbnailTransparencyDetail& transparency);

    // The cooked dependency list, or the detail's diagnostic when it is empty.
    void drawDependencies(const Iridium::AssetThumbnailSourceDetail& detail);

} // namespace AssetDetailsView
