#include "assets/AssetActivityTracker.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <utility>

namespace Iridium {

    namespace {

        struct StageRow {
            std::string_view stage;
            std::string_view label;
            uint32_t step;
        };

        // Pipeline order per kind. Model cook stages are the glTF importer's
        // reportCookProgress stages plus the cooker's "importer"/"artifact" and
        // the services' own "prepare", "cache", "validate" and "publish".
        constexpr std::array kModelStages{
            StageRow{ "prepare", "Reading source", 1 },
            StageRow{ "importer", "Starting cook", 2 },
            StageRow{ "materials", "Compiling materials", 2 },
            StageRow{ "textures", "Processing textures", 3 },
            StageRow{ "geometry", "Building geometry", 4 },
            StageRow{ "geometry-lods", "Generating LODs", 5 },
            StageRow{ "model-product", "Packaging model", 6 },
            StageRow{ "artifact", "Writing artifact", 6 },
            StageRow{ "cache", "Reading cached cook", 6 },
            StageRow{ "validate", "Validating", 7 },
            StageRow{ "publish", "Publishing", 7 },
        };
        constexpr uint32_t kModelSteps = 7;

        constexpr std::array kEnvironmentStages{
            StageRow{ "prepare", "Reading source", 1 },
            StageRow{ "importer", "Filtering environment", 2 },
            StageRow{ "artifact", "Writing artifact", 3 },
            StageRow{ "cache", "Reading cached cook", 3 },
            StageRow{ "validate", "Validating", 4 },
        };
        constexpr uint32_t kEnvironmentSteps = 4;

        constexpr std::array kThumbnailStages{
            StageRow{ "prepare", "Reading source", 1 },
            StageRow{ "importer", "Cooking", 2 },
            StageRow{ "materials", "Cooking materials", 2 },
            StageRow{ "textures", "Cooking textures", 2 },
            StageRow{ "geometry", "Cooking geometry", 2 },
            StageRow{ "geometry-lods", "Cooking LODs", 2 },
            StageRow{ "model-product", "Cooking", 2 },
            StageRow{ "artifact", "Cooking", 2 },
            StageRow{ "cache", "Reading cached cook", 2 },
            StageRow{ "render", "Rendering previews", 3 },
        };
        constexpr uint32_t kThumbnailSteps = 3;

        constexpr std::array kImportStages{
            StageRow{ "copy", "Copying files", 1 },
            StageRow{ "discover", "Discovering contents", 2 },
            StageRow{ "catalog", "Updating catalog", 3 },
        };
        constexpr uint32_t kImportSteps = 3;

        constexpr std::array kSettingsStages{
            StageRow{ "settings", "Writing import settings", 1 },
            StageRow{ "catalog", "Updating catalog", 2 },
        };
        constexpr uint32_t kSettingsSteps = 2;

        constexpr std::array kRefreshStages{
            StageRow{ "catalog", "Scanning assets", 1 },
        };
        constexpr uint32_t kRefreshSteps = 1;

        template <size_t N>
        AssetActivityStageInfo find(const std::array<StageRow, N>& rows, uint32_t steps,
            std::string_view stage) {
            for (const StageRow& row : rows) {
                if (row.stage == stage) return { row.label, row.step, steps };
            }
            return { {}, 0, steps };
        }

        std::string displayLabel(AssetActivityKind kind, std::string_view sourcePath) {
            if (sourcePath.empty()) {
                return kind == AssetActivityKind::CatalogRefresh ? "asset catalog" : "asset";
            }
            const std::filesystem::path path{ std::string(sourcePath) };
            std::string name = path.filename().generic_string();
            return name.empty() ? std::string(sourcePath) : name;
        }

        bool finishedState(AssetActivityState state) {
            return state == AssetActivityState::Succeeded ||
                state == AssetActivityState::Failed ||
                state == AssetActivityState::Cancelled;
        }

    } // namespace

    AssetActivityStageInfo assetActivityStageInfo(
        AssetActivityKind kind, std::string_view stage) {
        switch (kind) {
        case AssetActivityKind::ModelCook:
        case AssetActivityKind::ModelReload:
            return find(kModelStages, kModelSteps, stage);
        case AssetActivityKind::EnvironmentCook:
            return find(kEnvironmentStages, kEnvironmentSteps, stage);
        case AssetActivityKind::Thumbnail:
            return find(kThumbnailStages, kThumbnailSteps, stage);
        case AssetActivityKind::Import:
            return find(kImportStages, kImportSteps, stage);
        case AssetActivityKind::ImportSettings:
            return find(kSettingsStages, kSettingsSteps, stage);
        case AssetActivityKind::CatalogRefresh:
            return find(kRefreshStages, kRefreshSteps, stage);
        }
        return {};
    }

    std::string_view assetActivityVerb(AssetActivityKind kind) {
        switch (kind) {
        case AssetActivityKind::Import: return "Importing";
        case AssetActivityKind::ImportSettings: return "Applying settings";
        case AssetActivityKind::CatalogRefresh: return "Refreshing";
        case AssetActivityKind::ModelCook: return "Cooking";
        case AssetActivityKind::EnvironmentCook: return "Cooking";
        case AssetActivityKind::ModelReload: return "Reloading";
        case AssetActivityKind::Thumbnail: return "Previewing";
        }
        return "Working on";
    }

    uint64_t AssetActivityTracker::queue(AssetActivityKind kind, std::string_view sourcePath) {
        std::lock_guard lock(mutex_);
        const uint64_t id = nextId_++;
        AssetActivity& activity = active_[id];
        activity.id = id;
        activity.kind = kind;
        activity.state = AssetActivityState::Queued;
        activity.label = displayLabel(kind, sourcePath);
        activity.sourcePath = std::string(sourcePath);
        activity.stageLabel = "Waiting";
        activity.stepCount = assetActivityStageInfo(kind, {}).stepCount;
        activity.queuedAt = Clock::now();
        return id;
    }

    uint64_t AssetActivityTracker::begin(AssetActivityKind kind, std::string_view sourcePath,
        std::string_view stage, std::string_view detail) {
        const uint64_t id = queue(kind, sourcePath);
        start(id, stage, detail);
        return id;
    }

    void AssetActivityTracker::start(uint64_t id, std::string_view stage, std::string_view detail) {
        std::lock_guard lock(mutex_);
        const auto found = active_.find(id);
        if (found == active_.end()) return;
        AssetActivity& activity = found->second;
        if (activity.state == AssetActivityState::Queued) {
            activity.state = AssetActivityState::Running;
            activity.startedAt = Clock::now();
        }
        applyStage(activity, stage, 0, 0, detail);
    }

    void AssetActivityTracker::progress(uint64_t id, std::string_view stage, uint64_t completed,
        uint64_t total, std::string_view detail) {
        std::lock_guard lock(mutex_);
        const auto found = active_.find(id);
        if (found == active_.end()) return;
        AssetActivity& activity = found->second;
        if (activity.state == AssetActivityState::Queued) {
            activity.state = AssetActivityState::Running;
            activity.startedAt = Clock::now();
        }
        applyStage(activity, stage, completed, total, detail);
    }

    void AssetActivityTracker::applyStage(AssetActivity& activity, std::string_view stage,
        uint64_t completed, uint64_t total, std::string_view detail) {
        const AssetActivityStageInfo info = assetActivityStageInfo(activity.kind, stage);
        activity.stage = std::string(stage);
        activity.stageLabel = info.label.empty() ? std::string(stage) : std::string(info.label);
        activity.completed = completed;
        activity.total = total;
        activity.detail = std::string(detail);
        activity.stepCount = info.stepCount;
        // Stages arrive from worker threads; an earlier stage's late report
        // keeps the step and the bar where they are.
        if (info.step != 0) activity.step = std::max(activity.step, info.step);
        if (activity.stepCount != 0 && activity.step != 0) {
            const float within = total != 0 && info.step == activity.step
                ? static_cast<float>(std::min(completed, total)) / static_cast<float>(total)
                : 0.0f;
            const float estimate =
                (static_cast<float>(activity.step - 1u) + within) /
                static_cast<float>(activity.stepCount);
            activity.fraction = std::clamp(std::max(activity.fraction, estimate), 0.0f, 1.0f);
        }
    }

    void AssetActivityTracker::finish(uint64_t id, AssetActivityState state,
        std::string_view diagnostic) {
        if (!finishedState(state)) return;
        std::lock_guard lock(mutex_);
        const auto found = active_.find(id);
        if (found == active_.end()) return;
        AssetActivity activity = std::move(found->second);
        active_.erase(found);
        activity.state = state;
        activity.finishedAt = Clock::now();
        if (activity.startedAt == Clock::time_point{}) activity.startedAt = activity.finishedAt;
        activity.diagnostic = std::string(diagnostic);
        activity.cancellable = false;
        if (const auto control = controls_.find(id); control != controls_.end()) {
            control->second.cancel = {};
            if (state == AssetActivityState::Cancelled && control->second.retry) {
                activity.retryable = true;
            }
            else {
                controls_.erase(control);
            }
        }
        if (state == AssetActivityState::Succeeded) {
            activity.fraction = 1.0f;
            ++succeededTotal_;
        }
        else if (state == AssetActivityState::Failed) {
            ++failedTotal_;
        }
        recent_.push_front(std::move(activity));
        while (recent_.size() > retention_.maximumRecent) {
            controls_.erase(recent_.back().id);
            recent_.pop_back();
        }
    }

    void AssetActivityTracker::setCancel(uint64_t id, std::function<void()> cancel,
        std::function<void()> retry) {
        if (!cancel) return;
        std::lock_guard lock(mutex_);
        const auto found = active_.find(id);
        if (found == active_.end()) return;
        found->second.cancellable = true;
        controls_[id] = Control{ std::move(cancel), std::move(retry) };
    }

    bool AssetActivityTracker::requestCancel(uint64_t id) {
        std::vector<std::function<void()>> callbacks;
        {
            std::lock_guard lock(mutex_);
            const auto found = active_.find(id);
            if (found == active_.end()) return false;
            const std::string sourcePath = found->second.sourcePath;
            for (auto& [otherId, activity] : active_) {
                const bool sameWork = otherId == id ||
                    (activity.kind == AssetActivityKind::Thumbnail &&
                        !sourcePath.empty() && activity.sourcePath == sourcePath);
                if (!sameWork || !activity.cancellable || activity.cancelRequested) continue;
                const auto control = controls_.find(otherId);
                if (control == controls_.end() || !control->second.cancel) continue;
                activity.cancelRequested = true;
                callbacks.push_back(control->second.cancel);
            }
        }
        for (const std::function<void()>& callback : callbacks) callback();
        return !callbacks.empty();
    }

    bool AssetActivityTracker::requestRetry(uint64_t id) {
        std::function<void()> retry;
        {
            std::lock_guard lock(mutex_);
            const auto control = controls_.find(id);
            if (control == controls_.end() || !control->second.retry) return false;
            retry = std::move(control->second.retry);
            controls_.erase(control);
            for (AssetActivity& activity : recent_) {
                if (activity.id == id) activity.retryable = false;
            }
        }
        retry();
        return true;
    }

    void AssetActivityTracker::pruneRecentLocked(Clock::time_point now) const {
        std::erase_if(recent_, [&](const AssetActivity& activity) {
            const auto keep = activity.state == AssetActivityState::Succeeded
                ? retention_.succeeded : retention_.failed;
            if (now - activity.finishedAt <= keep) return false;
            controls_.erase(activity.id);
            return true;
        });
    }

    std::function<void(const AssetCookContext::Progress&)>
        AssetActivityTracker::cookObserver(uint64_t id) {
        return [this, id](const AssetCookContext::Progress& progress) {
            this->progress(id, progress.stage, progress.completed, progress.total,
                progress.detail);
        };
    }

    AssetActivitySnapshot AssetActivityTracker::snapshot(Clock::time_point now) const {
        AssetActivitySnapshot result;
        std::lock_guard lock(mutex_);
        for (const auto& [id, activity] : active_) {
            (activity.state == AssetActivityState::Queued ? result.queued : result.running)
                .push_back(activity);
        }
        pruneRecentLocked(now);
        result.recent.assign(recent_.begin(), recent_.end());
        result.succeededTotal = succeededTotal_;
        result.failedTotal = failedTotal_;
        return result;
    }

    bool AssetActivityTracker::idle() const {
        std::lock_guard lock(mutex_);
        return active_.empty();
    }

    AssetActivityScope::~AssetActivityScope() {
        if (!finished_) cancel("Stopped before completing (superseded or failed; see the Console).");
    }

    void AssetActivityScope::stage(std::string_view stage, std::string_view detail,
        uint64_t completed, uint64_t total) {
        if (tracker_ && !finished_) tracker_->progress(id_, stage, completed, total, detail);
    }

    std::function<void(const AssetCookContext::Progress&)> AssetActivityScope::cookObserver() {
        if (!tracker_) return {};
        return tracker_->cookObserver(id_);
    }

    void AssetActivityScope::setCancel(std::function<void()> cancel,
        std::function<void()> retry) {
        if (tracker_ && !finished_) tracker_->setCancel(id_, std::move(cancel), std::move(retry));
    }

    void AssetActivityScope::succeed() {
        if (finished_) return;
        finished_ = true;
        if (tracker_) tracker_->finish(id_, AssetActivityState::Succeeded);
    }

    void AssetActivityScope::cancel(std::string_view diagnostic) {
        if (finished_) return;
        finished_ = true;
        if (tracker_) tracker_->finish(id_, AssetActivityState::Cancelled, diagnostic);
    }

    void AssetActivityScope::fail(std::string_view diagnostic) {
        if (finished_) return;
        finished_ = true;
        if (tracker_) tracker_->finish(id_, AssetActivityState::Failed, diagnostic);
    }

    std::shared_ptr<AssetActivityScope> beginAssetActivity(AssetActivityTracker* tracker,
        AssetActivityKind kind, std::string_view sourcePath, std::string_view stage,
        std::string_view detail) {
        const uint64_t id = tracker ? tracker->begin(kind, sourcePath, stage, detail) : 0;
        return std::make_shared<AssetActivityScope>(tracker, id);
    }

} // namespace Iridium
