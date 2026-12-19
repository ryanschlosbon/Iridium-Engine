#pragma once

// Editor-facing record of asset work in flight: imports, catalog updates and
// cooks. Services report coarse stages from any thread; the asset browser
// reads a snapshot once per frame for its status bar. Diagnostics only: no
// cook, import or publication decision reads this state.
//
// It also carries the user's Cancel and Retry requests back to the service
// that owns an activity: a service registers callbacks for its activity, and
// the status bar asks the tracker to run them. The tracker itself decides
// nothing.

#include "assets/cooker/ImporterRegistry.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace Iridium {

    enum class AssetActivityKind : uint8_t {
        Import,
        ImportSettings,
        CatalogRefresh,
        ModelCook,
        EnvironmentCook,
        ModelReload,
        Thumbnail,
    };

    enum class AssetActivityState : uint8_t {
        Queued,
        Running,
        Succeeded,
        Failed,
        Cancelled,
    };

    struct AssetActivity {
        using Clock = std::chrono::steady_clock;

        uint64_t id = 0;
        AssetActivityKind kind = AssetActivityKind::ModelCook;
        AssetActivityState state = AssetActivityState::Queued;
        // File name for display; the root-relative source path for tooltips.
        std::string label;
        std::string sourcePath;
        // Raw stage id as reported ("textures") and its display label.
        std::string stage;
        std::string stageLabel;
        std::string detail;
        uint64_t completed = 0;
        uint64_t total = 0;
        // Pipeline step of the current stage, 1-based, out of stepCount.
        uint32_t step = 0;
        uint32_t stepCount = 0;
        // Overall estimate in [0, 1]; never decreases while running.
        float fraction = 0.0f;
        Clock::time_point queuedAt{};
        Clock::time_point startedAt{};
        Clock::time_point finishedAt{};
        std::string diagnostic;
        // The owning service registered a way to stop this activity, and
        // whether the user already asked for it.
        bool cancellable = false;
        bool cancelRequested = false;
        // A cancelled activity whose service can start it again on request.
        bool retryable = false;
    };

    struct AssetActivitySnapshot {
        // Oldest first.
        std::vector<AssetActivity> running;
        std::vector<AssetActivity> queued;
        // Finished within the retention window, newest first.
        std::vector<AssetActivity> recent;
        uint64_t succeededTotal = 0;
        uint64_t failedTotal = 0;
    };

    class AssetActivityTracker {
    public:
        using Clock = AssetActivity::Clock;

        struct Retention {
            std::chrono::milliseconds succeeded{ 6000 };
            std::chrono::milliseconds failed{ 60000 };
            size_t maximumRecent = 16;
        };

        AssetActivityTracker() = default;
        explicit AssetActivityTracker(Retention retention) : retention_(retention) {}

        // Returns the new activity's id (never 0).
        uint64_t queue(AssetActivityKind kind, std::string_view sourcePath);
        // queue() + start() in one step.
        uint64_t begin(AssetActivityKind kind, std::string_view sourcePath,
            std::string_view stage, std::string_view detail = {});
        void start(uint64_t id, std::string_view stage, std::string_view detail = {});
        // Unknown or finished ids are ignored, so late worker callbacks are safe.
        void progress(uint64_t id, std::string_view stage, uint64_t completed,
            uint64_t total, std::string_view detail);
        void finish(uint64_t id, AssetActivityState state, std::string_view diagnostic = {});
        // An observer for AssetCookContext::progress that forwards to this id.
        [[nodiscard]] std::function<void(const AssetCookContext::Progress&)> cookObserver(uint64_t id);

        // How to stop a queued or running activity, and optionally how to
        // start it again after the user cancelled it. The callbacks run on
        // the thread that calls requestCancel/requestRetry (the editor's main
        // thread), outside the tracker's lock; they must stay valid until the
        // service finishes the activity (cancel) or shuts down (retry).
        // Ignored for unknown or finished ids.
        void setCancel(uint64_t id, std::function<void()> cancel,
            std::function<void()> retry = {});
        // The user asked to stop the activity: runs its cancel callback, and
        // those of thumbnail activities on the same source (a preview of the
        // cancelled cook would otherwise keep the same cook running). The
        // service still finishes the activity itself, as Cancelled. Returns
        // false when no callback ran.
        bool requestCancel(uint64_t id);
        // The user asked to run a cancelled activity again. Returns false
        // when the activity is not a retryable recent result.
        bool requestRetry(uint64_t id);

        [[nodiscard]] AssetActivitySnapshot snapshot(Clock::time_point now = Clock::now()) const;
        [[nodiscard]] bool idle() const;

    private:
        void applyStage(AssetActivity& activity, std::string_view stage, uint64_t completed,
            uint64_t total, std::string_view detail);
        struct Control {
            std::function<void()> cancel;
            std::function<void()> retry;
        };
        void pruneRecentLocked(Clock::time_point now) const;

        Retention retention_{};
        mutable std::mutex mutex_;
        uint64_t nextId_ = 1;
        std::map<uint64_t, AssetActivity> active_;
        mutable std::deque<AssetActivity> recent_;
        // Callbacks of active activities (cancel) and of cancelled recent
        // results (retry), by activity id.
        mutable std::map<uint64_t, Control> controls_;
        uint64_t succeededTotal_ = 0;
        uint64_t failedTotal_ = 0;
    };

    // Display label and pipeline step for a reported stage. Unknown stages keep
    // their id as the label and the previous step.
    struct AssetActivityStageInfo {
        std::string_view label;
        uint32_t step = 0;      // 1-based; 0 = unknown
        uint32_t stepCount = 0;
    };
    [[nodiscard]] AssetActivityStageInfo assetActivityStageInfo(
        AssetActivityKind kind, std::string_view stage);
    [[nodiscard]] std::string_view assetActivityVerb(AssetActivityKind kind);

    // Finishes the activity when the last owner releases it: Cancelled unless
    // succeed(), cancel() or fail() ran first. Shared by a service's prepare
    // and cook-continuation phases.
    class AssetActivityScope {
    public:
        AssetActivityScope(AssetActivityTracker* tracker, uint64_t id)
            : tracker_(tracker), id_(id) {}
        ~AssetActivityScope();
        AssetActivityScope(const AssetActivityScope&) = delete;
        AssetActivityScope& operator=(const AssetActivityScope&) = delete;

        [[nodiscard]] uint64_t id() const noexcept { return id_; }
        void stage(std::string_view stage, std::string_view detail = {},
            uint64_t completed = 0, uint64_t total = 0);
        [[nodiscard]] std::function<void(const AssetCookContext::Progress&)> cookObserver();
        // See AssetActivityTracker::setCancel.
        void setCancel(std::function<void()> cancel, std::function<void()> retry = {});
        void succeed();
        void cancel(std::string_view diagnostic = {});
        void fail(std::string_view diagnostic);

    private:
        AssetActivityTracker* tracker_ = nullptr;
        uint64_t id_ = 0;
        bool finished_ = false;
    };

    // Null tracker: returns a scope that does nothing.
    [[nodiscard]] std::shared_ptr<AssetActivityScope> beginAssetActivity(
        AssetActivityTracker* tracker, AssetActivityKind kind,
        std::string_view sourcePath, std::string_view stage,
        std::string_view detail = {});

} // namespace Iridium
