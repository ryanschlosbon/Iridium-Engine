#pragma once

// M9c C5c: loads look LUTs (iridium.color-lut) by catalog record: cook through the DDC
// (a warm receipt skips the parse), read the product, publish the CPU table. Modelled
// on AssetEnvironmentPreparationService: one Background strand, the cook finished in
// its DDC continuation (no blocking wait), results taken on the main thread.

#include "assets/AssetCatalog.h"
#include "assets/AssetDiscovery.h"
#include "assets/cooker/AssetCooker.h"
#include "assets/cooker/ImporterRegistry.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "renderer/color/ColorLut.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

namespace Iridium {

    namespace Tasks {
        class FunctionStrand;
        class TaskSystem;
    }

    struct PreparedColorLut {
        AssetGuid assetGuid;
        bool succeeded = false;
        std::shared_ptr<const Color::ColorLut> lut;
        std::string diagnostic;
    };

    class ColorLutPreparationService {
    public:
        ColorLutPreparationService(Tasks::TaskSystem& tasks, std::vector<AssetRoot> roots,
            std::shared_ptr<LocalDerivedDataCache> cache, CookTarget target);
        ~ColorLutPreparationService();
        ColorLutPreparationService(const ColorLutPreparationService&) = delete;
        ColorLutPreparationService& operator=(const ColorLutPreparationService&) = delete;

        // False when the asset is already pending. The record must be a ready
        // iridium.color-lut root asset.
        [[nodiscard]] bool request(const AssetCatalogRecord& record);
        [[nodiscard]] std::vector<PreparedColorLut> takeResults();
        [[nodiscard]] bool pending(AssetGuid assetGuid) const;
        void shutdown() noexcept;

    private:
        void runNext();
        void publish(PreparedColorLut result);

        std::vector<AssetRoot> roots_;
        std::shared_ptr<LocalDerivedDataCache> cache_;
        CookTarget target_;
        ImporterRegistry importers_;
        mutable std::mutex mutex_;
        std::deque<AssetCatalogRecord> requests_;
        std::vector<PreparedColorLut> results_;
        std::set<AssetGuid> pending_;
        bool shutdown_ = false;
        uint32_t cooksInFlight_ = 0;
        std::condition_variable cooksIdle_;
        std::stop_source stop_;
        std::unique_ptr<Tasks::FunctionStrand> strand_;
    };

} // namespace Iridium
