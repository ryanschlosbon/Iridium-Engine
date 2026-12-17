#pragma once

// M9c C5c: the look-LUT picker shared by Project Settings and the Post: Grading
// inspector: a combo of the catalog's ready iridium.color-lut assets (project roots),
// queried while the combo is open.

#include "assets/AssetCatalog.h"
#include "core/types/AssetGuid.h"

#include <vector>

namespace Iridium {

    [[nodiscard]] std::vector<AssetCatalogRecord> catalogColorLuts(const AssetCatalog* catalog);

    // True when the choice changed `guid` (nil = None). `catalog` may be null (the
    // combo then offers None only and says why).
    bool drawColorLutPicker(const char* label, AssetGuid& guid, const AssetCatalog* catalog);

} // namespace Iridium
