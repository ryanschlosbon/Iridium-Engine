#include "app/ColorLutLibrary.h"

#include "assets/AssetCatalog.h"
#include "assets/color/ColorLutPreparationService.h"
#include "assets/color/ColorLutProduct.h"

#include <algorithm>

namespace Iridium {

    bool ColorLutLibrary::update(ColorLutPreparationService* service) {
        if (!service) return false;
        bool arrived = false;
        for (PreparedColorLut& result : service->takeResults()) {
            Entry& entry = entries_[result.assetGuid];
            entry.requested = true;
            if (result.succeeded) {
                entry.lut = std::move(result.lut);
                entry.diagnostic.clear();
                arrived = true;
            } else {
                entry.diagnostic = std::move(result.diagnostic);
            }
        }
        return arrived;
    }

    std::shared_ptr<const Color::ColorLut> ColorLutLibrary::find(AssetGuid guid,
        const std::map<AssetGuid, std::shared_ptr<const Color::ColorLut>>& files,
        const AssetCatalog* catalog, ColorLutPreparationService* service) {
        if (guid.isNil()) return nullptr;
        if (const auto file = files.find(guid); file != files.end()) return file->second;
        Entry& entry = entries_[guid];
        if (entry.lut || entry.requested) return entry.lut;
        if (!catalog || !service) {
            entry.requested = true;
            entry.diagnostic = "No asset catalog: the look LUT cannot load.";
            return nullptr;
        }
        const std::vector<AssetCatalogRecord> records = catalog->recordsForGuid(guid);
        const auto record = std::ranges::find_if(records, [](const AssetCatalogRecord& r) {
            return !r.parentGuid && r.assetType == kColorLutAssetType &&
                r.status == AssetCatalogStatus::Ready;
        });
        if (record == records.end()) {
            // Not catalogued yet (a scan may still be running): ask again later.
            entry.diagnostic = "Not a ready look LUT asset in the catalog.";
            return nullptr;
        }
        entry.requested = true;
        entry.diagnostic.clear();
        (void)service->request(*record);
        return nullptr;
    }

    std::string ColorLutLibrary::diagnostic(AssetGuid guid) const {
        const auto entry = entries_.find(guid);
        return entry == entries_.end() ? std::string{} : entry->second.diagnostic;
    }

} // namespace Iridium
