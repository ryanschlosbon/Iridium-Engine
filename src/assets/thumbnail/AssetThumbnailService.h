#pragma once

#include "assets/AssetActivityTracker.h"
#include "assets/AssetCatalog.h"
#include "assets/AssetDiscovery.h"
#include "assets/AssetImport.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "assets/thumbnail/AssetThumbnail.h"
#include "material/SourceMaterial.h"

#include <condition_variable>
#include <deque>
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

    struct AssetThumbnailAssociation {
        AssetGuid parentGuid;
        AssetGuid childGuid;

        auto operator<=>(const AssetThumbnailAssociation&)
            const = default;
    };

    struct AssetThumbnailTransparencyDetail {
        AssetGuid assetGuid;
        CompiledTransparencyPolicy policy;
        uint32_t runtimePrimitiveCount = 0;
        bool uniformPolicy = true;

        bool operator==(const AssetThumbnailTransparencyDetail&)
            const = default;
    };

    struct PreparedAssetThumbnailBatch {
        AssetGuid rootAssetGuid;
        std::string sourceCookKey;
        std::vector<AssetThumbnailPixels> thumbnails;
        std::string settingsJson;
        std::map<AssetGuid, nlohmann::json> materialSourceValues;
        std::map<AssetGuid, SourceMaterial> materialSources;
        std::vector<AssetDependency> dependencies;
        std::vector<AssetThumbnailAssociation>
            associations;
        std::vector<AssetThumbnailTransparencyDetail>
            transparencyDetails;
        std::string deferredReason;
        std::string diagnostic;
    };

    struct AssetThumbnailServiceStats {
        uint64_t rootsQueued = 0;
        uint64_t rootsCancelled = 0;
        uint64_t thumbnailsProduced = 0;
        uint64_t thumbnailsFailed = 0;
        uint32_t queuedRoots = 0;
        uint32_t demandedAssets = 0;
        bool active = false;
    };

    enum class AssetThumbnailStatus : uint8_t {
        Unavailable,
        Pending,
        Prepared,
        Ready,
        Failed,
    };

    struct AssetThumbnailInfo {
        AssetThumbnailStatus status =
            AssetThumbnailStatus::Unavailable;
        std::string diagnostic;
    };

    struct AssetThumbnailSourceDetail {
        bool available = false;
        std::string sourceCookKey;
        std::string settingsJson;
        std::map<AssetGuid, nlohmann::json> materialSourceValues;
        std::map<AssetGuid, SourceMaterial> materialSources;
        std::vector<AssetDependency> dependencies;
        std::vector<AssetThumbnailAssociation>
            associations;
        std::vector<AssetThumbnailTransparencyDetail>
            transparencyDetails;
        std::string diagnostic;
    };

    class AssetThumbnailService {
    public:
        // Roots prepare one at a time on a Background strand of the task
        // system (M7R R5b.2).
        AssetThumbnailService(
            Tasks::TaskSystem& tasks,
            std::filesystem::path assetRoot,
            std::filesystem::path ddcRoot,
            CookTarget target,
            EngineLog* log = nullptr);
        AssetThumbnailService(
            Tasks::TaskSystem& tasks,
            std::filesystem::path assetRoot,
            std::shared_ptr<LocalDerivedDataCache> cache,
            CookTarget target,
            EngineLog* log = nullptr);
        // Multi-root form: each record resolves under its own assetRoot.
        AssetThumbnailService(
            Tasks::TaskSystem& tasks,
            std::vector<AssetRoot> roots,
            std::shared_ptr<LocalDerivedDataCache> cache,
            CookTarget target,
            EngineLog* log = nullptr);
        ~AssetThumbnailService();

        AssetThumbnailService(
            const AssetThumbnailService&) = delete;
        AssetThumbnailService& operator=(
            const AssetThumbnailService&) = delete;

        // Replaces the visible demand set. Queued roots that are no longer
        // visible are cancelled; an active root may finish CPU work, but its
        // no-longer-demanded pixels are discarded before crossing threads.
        void setDemand(
            std::span<const AssetCatalogRecord> visibleRecords);
        // Adds a second demand source for assets that must remain inspectable
        // even when their browser tile is outside the current page.
        void setPinnedDemand(
            std::span<const AssetCatalogRecord> records);
        void setViewerDemand(std::span<const AssetCatalogRecord> records);
        // Keeps at most one selected record in a separate high-resolution
        // preview lane. It never raises the browser-grid thumbnail extent.
        void setDetailDemand(
            std::span<const AssetCatalogRecord> sourceRecords,
            std::optional<AssetGuid> selectedAsset);
        void invalidate(AssetGuid rootAssetGuid);
        void markPublished(AssetGuid assetGuid);
        void markEvicted(AssetGuid assetGuid);
        void reportFailure(
            AssetGuid assetGuid,
            std::string diagnostic);
        [[nodiscard]] bool isDemanded(
            AssetGuid assetGuid) const;
        [[nodiscard]] bool isDetailDemanded(
            AssetGuid assetGuid) const;
        [[nodiscard]] AssetThumbnailInfo info(
            AssetGuid assetGuid) const;
        [[nodiscard]] std::vector<
            AssetThumbnailInfo> info(
                std::span<const AssetGuid>
                    assetGuids) const;
        [[nodiscard]] AssetThumbnailSourceDetail
            sourceDetail(
                AssetGuid assetGuid) const;
        [[nodiscard]] std::vector<
            PreparedAssetThumbnailBatch> takeResults();
        [[nodiscard]] AssetThumbnailServiceStats stats() const;
        // Optional editor status reporting; set before the first demand.
        void setActivityTracker(AssetActivityTracker* tracker) noexcept {
            activity_ = tracker;
        }
        void shutdown() noexcept;

    private:
        struct Job {
            AssetGuid rootAssetGuid;
            AssetCatalogRecord rootRecord;
            std::vector<AssetCatalogRecord> records;
            uint32_t extent =
                kAssetThumbnailExtent;
            bool detail = false;
        };

        struct ThumbnailCook;
        [[nodiscard]] bool prepareCook(const Job& job,
            std::stop_token stopToken, ThumbnailCook& cook);
        [[nodiscard]] PreparedAssetThumbnailBatch finishCook(
            const Job& job, std::stop_token stopToken,
            ThumbnailCook& cook, const DdcRequestResult& cooked);
        // Publishes a finished root; false when the service shut down.
        [[nodiscard]] bool completeJob(const Job& job,
            PreparedAssetThumbnailBatch result, std::stop_token stopToken);
        void queueMissingLocked(
            std::map<AssetGuid, Job> grouped);
        [[nodiscard]] static std::map<
            AssetGuid, Job> groupDemand(
                std::span<const
                    AssetCatalogRecord> records);
        void rebuildDemandLocked();
        // Runs queued roots until the queue is empty (a strand item).
        void drain();

        // Locks mutex_; on unlock, posts a drain when work was queued under
        // it (drainRequested_) and none is scheduled.
        class DrainLock final {
        public:
            explicit DrainLock(AssetThumbnailService& service);
            ~DrainLock();
            DrainLock(const DrainLock&) = delete;
            DrainLock& operator=(const DrainLock&) = delete;

        private:
            AssetThumbnailService& service_;
        };

        std::vector<AssetRoot> roots_;
        std::shared_ptr<LocalDerivedDataCache>
            cache_;
        CookTarget target_;
        ImporterRegistry importers_;
        mutable std::mutex mutex_;
        std::deque<Job> jobs_;
        std::vector<PreparedAssetThumbnailBatch>
            results_;
        std::map<AssetGuid, Job> demandByRoot_;
        std::map<AssetGuid, Job>
            visibleDemandByRoot_;
        std::map<AssetGuid, Job>
            pinnedDemandByRoot_;
        std::map<AssetGuid, Job> viewerDemandByRoot_;
        std::optional<Job> detailDemand_;
        std::optional<AssetGuid>
            detailAsset_;
        std::set<AssetGuid> demandedAssets_;
        std::set<AssetGuid> completedAssets_;
        std::map<AssetGuid, AssetThumbnailInfo>
            info_;
        std::map<AssetGuid, AssetGuid>
            rootByAsset_;
        std::map<AssetGuid,
            AssetThumbnailSourceDetail>
            detailByRoot_;
        std::optional<AssetGuid> activeRoot_;
        AssetThumbnailServiceStats stats_;
        bool shutdown_ = false;
        bool drainRequested_ = false;
        bool drainScheduled_ = false;
        bool cookInFlight_ = false;
        std::condition_variable cookIdle_;
        std::stop_source stop_;
        EngineLog* log_ = nullptr;
        AssetActivityTracker* activity_ = nullptr;
        // Declared last: drained in shutdown() before the state above goes.
        std::unique_ptr<Tasks::FunctionStrand> strand_;
    };

} // namespace Iridium
