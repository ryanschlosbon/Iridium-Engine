#pragma once

#include "assets/AssetActivityTracker.h"
#include "assets/AssetCatalog.h"
#include "assets/AssetDiscovery.h"
#include "assets/AssetImport.h"
#include "assets/AssetRequestStop.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "assets/environment/EnvironmentProduct.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <map>
#include <set>
#include <stop_token>
#include <vector>

namespace Iridium {

    class EngineLog;
    namespace Tasks {
        class FunctionStrand;
        class TaskSystem;
    }

    // The editor's environment cook identity. The sky, reflection probes and
    // the asset browser's HDRI thumbnails share it, so one HDRI is cooked
    // once and stored once.
    inline constexpr std::string_view kEditorEnvironmentCookFeatureVersion =
        "reflection-resolution-v3";

    struct PreparedCatalogEnvironment {
        AssetGuid assetGuid;
        bool succeeded = false;
        // The user cancelled the cook (succeeded is false and `diagnostic`
        // says so). Nothing was published: an environment that was already
        // resident keeps its previous product, and one that never loaded
        // leaves the scene on the environment it had.
        bool cancelled = false;
        std::shared_ptr<CookedArtifact> artifact;
        std::shared_ptr<CookedEnvironmentProductData> product;
        uint64_t gpuResidentBytes = 0;
        std::string diagnostic;
    };

    class AssetEnvironmentPreparationService {
    public:
        // Requests prepare one at a time on a Background strand of the task
        // system (M7R R5b.2).
        AssetEnvironmentPreparationService(
            Tasks::TaskSystem& tasks,
            std::filesystem::path assetRoot,
            std::shared_ptr<LocalDerivedDataCache> cache,
            CookTarget target,
            EngineLog* log = nullptr);
        // Multi-root form: each record resolves under its own assetRoot.
        AssetEnvironmentPreparationService(
            Tasks::TaskSystem& tasks,
            std::vector<AssetRoot> roots,
            std::shared_ptr<LocalDerivedDataCache> cache,
            CookTarget target,
            EngineLog* log = nullptr);
        ~AssetEnvironmentPreparationService();

        AssetEnvironmentPreparationService(
            const AssetEnvironmentPreparationService&) = delete;
        AssetEnvironmentPreparationService& operator=(
            const AssetEnvironmentPreparationService&) = delete;

        // Queues the environment's preparation. Returns false when it is
        // already pending, and while its cook stays cancelled (see cancel).
        [[nodiscard]] bool request(const AssetCatalogRecord& record);
        // Stops the queued or running preparation of this environment; its
        // result arrives as `cancelled`. The cook then stays cancelled:
        // request() refuses the GUID until its source file or import
        // settings change on disk, or resume() is called. Not persisted:
        // a new editor session requests it again. Returns false when the
        // GUID has no pending preparation. The activity bar's Cancel control
        // does the same through the activity tracker.
        bool cancel(AssetGuid assetGuid);
        // Whether request() currently refuses the GUID because of cancel().
        [[nodiscard]] bool cancelled(AssetGuid assetGuid) const;
        // Lets a cancelled environment be requested again (Retry).
        void resume(AssetGuid assetGuid);
        [[nodiscard]] std::vector<PreparedCatalogEnvironment> takeResults();
        [[nodiscard]] bool pending(AssetGuid assetGuid) const;
        // Optional editor status reporting; set before the first request.
        void setActivityTracker(AssetActivityTracker* tracker) noexcept {
            activity_ = tracker;
        }
        void shutdown() noexcept;

    private:
        struct CookState;
        // What a cancelled cook was built from: the block lifts when the
        // source or its sidecar changes.
        struct SourceStamp {
            std::filesystem::file_time_type sourceTime{};
            std::filesystem::file_time_type metadataTime{};
            uintmax_t sourceSize = 0;
            uintmax_t metadataSize = 0;
            bool operator==(const SourceStamp&) const = default;
        };
        struct CancelledCook {
            AssetCatalogRecord record;
            SourceStamp stamp;
            std::chrono::steady_clock::time_point nextCheck{};
        };
        [[nodiscard]] SourceStamp stampFor(const AssetCatalogRecord& record) const;
        // Marks the result cancelled and remembers the cook as cancelled.
        void concludeCancelled(const AssetCatalogRecord& record,
            const SourceStamp& stamp, PreparedCatalogEnvironment& result);
        [[nodiscard]] std::shared_ptr<CookState> prepareCook(
            const AssetCatalogRecord& record, std::stop_token stopToken,
            PreparedCatalogEnvironment& result);
        void finishCook(const CookState& state, const DdcRequestResult& cooked,
            PreparedCatalogEnvironment& result);
        void publish(const AssetCatalogRecord& record,
            PreparedCatalogEnvironment result);
        // Prepares the oldest queued request (a strand item); its cook
        // completes it through a continuation.
        void runNext();

        std::vector<AssetRoot> roots_;
        std::shared_ptr<LocalDerivedDataCache> cache_;
        CookTarget target_;
        ImporterRegistry importers_;
        mutable std::mutex mutex_;
        std::deque<AssetCatalogRecord> requests_;
        std::vector<PreparedCatalogEnvironment> results_;
        std::set<AssetGuid> pending_;
        // The stop state of the request being prepared or cooked, by GUID.
        std::map<AssetGuid, std::shared_ptr<AssetRequestStop>> active_;
        mutable std::map<AssetGuid, CancelledCook> cancelled_;
        // Cleared at shutdown: Retry callbacks held by the activity tracker
        // may outlive the service.
        std::shared_ptr<std::atomic<bool>> alive_ =
            std::make_shared<std::atomic<bool>>(true);
        bool shutdown_ = false;
        uint32_t cooksInFlight_ = 0;
        std::condition_variable cooksIdle_;
        std::stop_source stop_;
        EngineLog* log_ = nullptr;
        AssetActivityTracker* activity_ = nullptr;
        // Declared last: drained in shutdown() before the state above goes.
        std::unique_ptr<Tasks::FunctionStrand> strand_;
    };

} // namespace Iridium
