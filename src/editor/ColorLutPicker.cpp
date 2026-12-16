#include "editor/ColorLutPicker.h"

#include "assets/AssetDiscovery.h"
#include "assets/color/ColorLutProduct.h"
#include "imgui.h"

#include <filesystem>
#include <string>

namespace Iridium {

    std::vector<AssetCatalogRecord> catalogColorLuts(const AssetCatalog* catalog) {
        std::vector<AssetCatalogRecord> records;
        if (!catalog) return records;
        AssetCatalogQuery query;
        query.assetType = std::string(kColorLutAssetType);
        query.status = AssetCatalogStatus::Ready;
        query.includeSubassets = false;
        query.limit = 256;
        query.calculateTotalMatches = false;
        for (;;) {
            auto page = catalog->query(query);
            for (auto& record : page.records)
                if (isProjectContentRoot(record.assetRoot)) records.push_back(std::move(record));
            if (page.records.size() < query.limit) break;
            query.offset += query.limit;
        }
        return records;
    }

    bool drawColorLutPicker(const char* label, AssetGuid& guid, const AssetCatalog* catalog) {
        std::string preview = "None";
        if (!guid.isNil()) {
            preview = guid.toString();
            if (catalog)
                for (const AssetCatalogRecord& record : catalog->recordsForGuid(guid))
                    if (!record.parentGuid) {
                        preview = std::filesystem::path(record.sourcePath).filename().string();
                        break;
                    }
        }
        bool changed = false;
        if (ImGui::BeginCombo(label, preview.c_str())) {
            if (ImGui::Selectable("None", guid.isNil())) {
                changed = !guid.isNil();
                guid = {};
            }
            if (!catalog) ImGui::TextDisabled("No asset catalog in this run.");
            for (const AssetCatalogRecord& record : catalogColorLuts(catalog)) {
                const std::string name = record.sourcePath;
                if (ImGui::Selectable(name.c_str(), record.guid == guid)) {
                    changed = record.guid != guid;
                    guid = record.guid;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            ImGui::SetTooltip("A look LUT (.cube) applied ACEScct in and out at the end of\n"
                "the grade: Resolve's \"Export LUT\" from an ACEScct timeline.\n"
                "Display LUTs (Rec.709 in and out) are not looks.");
        return changed;
    }

} // namespace Iridium
