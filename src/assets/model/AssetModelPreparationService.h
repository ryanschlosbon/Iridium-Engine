#pragma once

#include "assets/AssetCatalog.h"
#include "assets/AssetDiscovery.h"
#include "assets/AssetActivityTracker.h"
#include "assets/AssetImport.h"
#include "assets/AssetRequestStop.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "assets/model/ModelProduct.h"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stop_token>
#include <vector>

namespace Iridium {

    class EngineLog;
    namespace Tasks {
        class FunctionStrand;
        class TaskSystem;
    }

    struct PreparedAssetCook;

    // The editor's model cook identity. Previews and thumbnails share it, so
    // they reuse one DDC entry. M7.9.1c: schema 8 parents whose texture views
    // are separate DDC children.
    inline constexpr std::string_view kEditorModelCookFeatureVersion =
        "m3.6-browser-model-v4+child-artifacts-v1";

    struct PreparedCatalogModel {
        AssetGuid assetGuid;
        bool succeeded = false;
        // The user cancelled the cook from the asset activity bar (succeeded
        // is false and `diagnostic` says so). Nothing was published.
        bool cancelled = false;
        std::shared_ptr<CookedArtifact> artifact;
        std::shared_ptr<CookedModelProductData> product;
        uint64_t cpuResidentBytes = 0;
        uint64_t gpuResidentBytes = 0;
        std::string diagnostic;
    };

    class AssetModelPreparationService {
    public:
        // Requests prepare one at a time on a Background strand of the task
        // system (M7R R5b.2).
        AssetModelPreparationService(
            Tasks::TaskSystem& tasks,
            std::filesystem::path assetRoot,
            std::filesystem::path ddcRoot,
            CookTarget target,
            EngineLog* log = nullptr);
        AssetModelPreparationService(
            Tasks::TaskSystem& tasks,
            std::filesystem::path assetRoot,
            std::shared_ptr<LocalDerivedDataCache> cache,
            CookTarget target,
            EngineLog* log = nullptr);
        // Multi-root form: each record resolves under its own assetRoot.
        AssetModelPreparationService(
            Tasks::TaskSystem& tasks,
            std::vector<AssetRoot> roots,
            std::shared_ptr<LocalDerivedDataCache> cache,
            CookTarget target,
            EngineLog* log = nullptr);
        ~AssetModelPreparationService();

        AssetModelPreparationService(
            const AssetModelPreparationService&) = delete;
        AssetModelPreparationService& operator=(
            const AssetModelPreparationService&) = delete;

        [[nodiscard]] bool request(const AssetCatalogRecord& record);
        [[nodiscard]] std::vector<PreparedCatalogModel> takeResults();
        [[nodiscard]] bool pending(AssetGuid assetGuid) const;
        // M7.9.2: moves a queued request to the front so it is prepared
        // next (the editor's viewed asset). Work already running is not
        // interrupted. Returns whether the request was queued.
        bool prioritize(AssetGuid assetGuid);
        // Stops the queued or running preparation of this model; its result
        // arrives as `cancelled`. The editor treats that like a failed cook:
        // it does not request the same source again by itself. Returns false
        // when the GUID has no pending preparation. The activity bar's Cancel
        // control does the same through the activity tracker.
        bool cancel(AssetGuid assetGuid);
        // Optional editor status reporting; set before the first request.
        void setActivityTracker(AssetActivityTracker* tracker) noexcept {
            activity_ = tracker;
        }
        // M8.3: also load a schema 10 model's cluster DAGs (the virtualized
        // geometry path). Set before the first request.
        void setLoadClusters(bool enabled, uint64_t pageBudgetBytes = 0) noexcept {
            loadClusters_ = enabled;
            clusterPageBudgetBytes_ = pageBudgetBytes;
        }
        void shutdown() noexcept;

    private:
        struct CookState;
        // The record's validated metadata (paths inside its root, same GUID).
        [[nodiscard]] AssetMetadataReadResult readRecordMetadata(
            const AssetCatalogRecord& record) const;
        // A source-parsed preparation, for rebuilding a receipt-prepared cook.
        [[nodiscard]] std::shared_ptr<const PreparedAssetCook> prepareFromSource(
            const AssetCatalogRecord& record, std::stop_token stopToken) const;
        [[nodiscard]] std::shared_ptr<CookState> prepareCook(
            const AssetCatalogRecord& record,
            std::stop_token stopToken,
            PreparedCatalogModel& result,
            AssetActivityScope& activity);
        void finishCook(const CookState& state,
            const DdcRequestResult& cooked,
            PreparedCatalogModel& result);
        void publish(const AssetCatalogRecord& record,
            PreparedCatalogModel result,
            const AssetRequestStop& stop,
            AssetActivityScope& activity);
        // Prepares the oldest queued request (a strand item); its cook
        // completes it through a continuation.
        void runNext();

        std::vector<AssetRoot> roots_;
        std::shared_ptr<LocalDerivedDataCache>
            cache_;
        CookTarget target_;
        ImporterRegistry importers_;
        mutable std::mutex mutex_;
        std::deque<AssetCatalogRecord> requests_;
        std::vector<PreparedCatalogModel> results_;
        std::set<AssetGuid> pending_;
        std::map<AssetGuid, uint64_t> queuedActivities_;
        // The stop state of the request being prepared or cooked, by GUID.
        std::map<AssetGuid, std::shared_ptr<AssetRequestStop>> active_;
        AssetActivityTracker* activity_ = nullptr;
        bool loadClusters_ = false;
        uint64_t clusterPageBudgetBytes_ = 0;
        bool shutdown_ = false;
        uint32_t cooksInFlight_ = 0;
        std::condition_variable cooksIdle_;
        std::stop_source stop_;
        EngineLog* log_ = nullptr;
        // Declared last: drained in shutdown() before the state above goes.
        std::unique_ptr<Tasks::FunctionStrand> strand_;
    };

} // namespace Iridium
