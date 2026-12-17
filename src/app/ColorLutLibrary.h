#pragma once

// M9c C5c: the look LUTs grades name, by GUID, on the main thread. A LUT comes from a
// grade file's "lut_file" (ApplicationConfig::fileColorLuts) or from the asset catalog
// through ColorLutPreparationService (loaded once, in the background). find() returns
// null until the data is ready; a grade applies no LUT step until then.

#include "core/types/AssetGuid.h"
#include "renderer/color/ColorLut.h"

#include <map>
#include <memory>
#include <string>

namespace Iridium {

    class AssetCatalog;
    class ColorLutPreparationService;

    class ColorLutLibrary {
    public:
        // Takes finished loads; true when a LUT became available this call.
        bool update(ColorLutPreparationService* service);

        // The LUT for `guid` (nil: null). The first miss on a catalog GUID requests it;
        // a failed load is not retried until retry().
        [[nodiscard]] std::shared_ptr<const Color::ColorLut> find(AssetGuid guid,
            const std::map<AssetGuid, std::shared_ptr<const Color::ColorLut>>& files,
            const AssetCatalog* catalog, ColorLutPreparationService* service);

        // A load's failure, or empty.
        [[nodiscard]] std::string diagnostic(AssetGuid guid) const;
        void retry(AssetGuid guid) { entries_.erase(guid); }
        void clear() { entries_.clear(); }

    private:
        struct Entry {
            std::shared_ptr<const Color::ColorLut> lut;
            bool requested = false;
            std::string diagnostic;
        };
        std::map<AssetGuid, Entry> entries_;
    };

} // namespace Iridium
