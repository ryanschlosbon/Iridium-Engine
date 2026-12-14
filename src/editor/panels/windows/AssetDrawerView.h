#pragma once

#include "assets/AssetBrowserModel.h"

#include <span>
#include <vector>

namespace Iridium {
    class AssetManager;
    struct AssetThumbnailSourceDetail;
    struct ModelAsset;
}

// The asset browser's model drawer: a horizontal strip of a source's material
// and model-primitive subassets in Material, Primitive and Transparent
// Primitive sections. The panel owns the cached entries and acts on what the
// user did (selection, opening in the Asset Viewer).
namespace AssetDrawerView {

    struct Entry {
        Iridium::AssetCatalogRecord record;
        Iridium::AssetBrowserDrawerSection section =
            Iridium::AssetBrowserDrawerSection::Unsupported;
    };

    // The material and model-primitive records, sectioned as not transparent.
    [[nodiscard]] std::vector<Entry> collect(
        std::span<const Iridium::AssetCatalogRecord> records);

    // Re-sections every entry. A primitive is transparent when its cooked
    // policy (from detail, else from runtimeModel) resolves to a class other
    // than None or Alpha Clip.
    void classify(std::vector<Entry>& entries,
        const Iridium::AssetThumbnailSourceDetail& detail,
        const Iridium::ModelAsset* runtimeModel);

    // Section order, then source key.
    void sort(std::vector<Entry>& entries);

    // What the user did this frame; the records point into the drawn entries.
    struct Interaction {
        const Iridium::AssetCatalogRecord* selected = nullptr;
        const Iridium::AssetCatalogRecord* opened = nullptr;
    };

    // Draws the sections in a horizontally scrolling child. Cards outside the
    // visible range are spacers; visibleGuids receives the drawn cards' GUIDs.
    Interaction draw(std::span<const Entry> entries,
        Iridium::AssetManager* assetManager,
        std::vector<Iridium::AssetGuid>& visibleGuids);

} // namespace AssetDrawerView
