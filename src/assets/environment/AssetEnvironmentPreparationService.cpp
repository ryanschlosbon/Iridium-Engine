#include "assets/environment/AssetEnvironmentPreparationService.h"

#include "assets/cooker/AssetCooker.h"
#include "assets/cooker/CookReceipt.h"
#include "core/EngineLog.h"
#include "core/tasks/TaskSystem.h"

#include <algorithm>
#include <stdexcept>

namespace Iridium {
namespace {

    std::string failureMessage(std::string prefix,
        const std::vector<CookDiagnostic>& diagnostics) {
        for (const CookDiagnostic& diagnostic : diagnostics) {
            if (diagnostic.severity == CookDiagnosticSeverity::Error) {
                return prefix + ": " + diagnostic.code + " " + diagnostic.message;
            }
        }
        return prefix;
    }

    bool isInsideRoot(const std::filesystem::path& root,
        const std::filesystem::path& candidate) {
        std::error_code error;
        const auto canonicalRoot = std::filesystem::weakly_canonical(root, error);
        if (error) return false;
        const auto canonicalCandidate =
            std::filesystem::weakly_canonical(candidate, error);
        if (error) return false;
        const auto relative = std::filesystem::relative(
            canonicalCandidate, canonicalRoot, error);
        return !error && !relative.empty() &&
            !relative.generic_string().starts_with("..");
    }

    constexpr std::string_view CancelledDiagnostic =
        "HDRI cook cancelled. It starts again when the HDRI's import settings "
        "or source file change, or from Retry in the asset activity bar.";
    // How often request() re-reads file times for a cancelled environment
    // that a scene keeps asking for.
    constexpr auto CancelledRecheckInterval = std::chrono::milliseconds(500);

    uint64_t residentBytes(const CookedEnvironmentProductData& product) {
        return static_cast<uint64_t>(product.radiance.size()) +
            product.irradiance.size() + product.prefilteredSpecular.size() +
            product.brdfLut.size();
    }

} // namespace

AssetEnvironmentPreparationService::AssetEnvironmentPreparationService(
    Tasks::TaskSystem& tasks,
    std::filesystem::path assetRoot,
    std::shared_ptr<LocalDerivedDataCache> cache,
    CookTarget target,
    EngineLog* log)
    : AssetEnvironmentPreparationService(tasks,
          std::vector<AssetRoot>{ AssetRoot{ "project", std::move(assetRoot) } },
          std::move(cache), std::move(target), log) {}

AssetEnvironmentPreparationService::AssetEnvironmentPreparationService(
    Tasks::TaskSystem& tasks,
    std::vector<AssetRoot> roots,
    std::shared_ptr<LocalDerivedDataCache> cache,
    CookTarget target,
    EngineLog* log)
    : roots_(std::move(roots)), cache_(std::move(cache)),
      target_(std::move(target)), importers_(createStandardAssetImporterRegistry()),
      log_(log) {
    if (roots_.empty() ||
        std::ranges::any_of(roots_,
            [](const AssetRoot& root) { return root.path.empty(); }) ||
        !cache_) {
        throw std::invalid_argument(
            "Catalog environment preparation requires an asset root and DDC.");
    }
    strand_ = std::make_unique<Tasks::FunctionStrand>(tasks,
        Tasks::TaskPriority::Background, "asset.environment.prepare");
}

AssetEnvironmentPreparationService::~AssetEnvironmentPreparationService() {
    shutdown();
}

bool AssetEnvironmentPreparationService::request(
    const AssetCatalogRecord& record) {
    if (record.guid.isNil() || record.parentGuid ||
        record.assetType != "iridium.environment" ||
        record.status != AssetCatalogStatus::Ready) {
        throw std::invalid_argument(
            "Catalog environment preparation requires one ready root environment.");
    }
    {
        std::lock_guard lock(mutex_);
        if (shutdown_) throw std::logic_error("Environment preparation is shut down.");
        if (pending_.contains(record.guid)) return false;
        if (const auto blocked = cancelled_.find(record.guid);
            blocked != cancelled_.end()) {
            const auto now = std::chrono::steady_clock::now();
            if (now < blocked->second.nextCheck) return false;
            if (stampFor(record) == blocked->second.stamp) {
                blocked->second.nextCheck = now + CancelledRecheckInterval;
                return false;
            }
            cancelled_.erase(blocked);
        }
        pending_.insert(record.guid);
        requests_.push_back(record);
        if (log_) log_->info("Asset Cook",
            "Queued HDRI environment preparation: " + record.sourcePath);
    }
    // One strand item per request, posted outside the mutex.
    (void)strand_->post([this] { runNext(); });
    return true;
}

std::vector<PreparedCatalogEnvironment>
AssetEnvironmentPreparationService::takeResults() {
    std::lock_guard lock(mutex_);
    std::vector<PreparedCatalogEnvironment> result;
    result.swap(results_);
    return result;
}

bool AssetEnvironmentPreparationService::pending(AssetGuid assetGuid) const {
    std::lock_guard lock(mutex_);
    return pending_.contains(assetGuid);
}

bool AssetEnvironmentPreparationService::cancel(AssetGuid assetGuid) {
    std::shared_ptr<AssetRequestStop> running;
    {
        std::lock_guard lock(mutex_);
        if (shutdown_ || !pending_.contains(assetGuid)) return false;
        const auto queued = std::ranges::find_if(requests_,
            [assetGuid](const AssetCatalogRecord& record) {
                return record.guid == assetGuid;
            });
        if (queued != requests_.end()) {
            // Not started: finish it here. Its strand item finds the queue
            // one shorter and prepares the next request, or nothing.
            const AssetCatalogRecord record = std::move(*queued);
            requests_.erase(queued);
            pending_.erase(assetGuid);
            cancelled_[assetGuid] = CancelledCook{ record, stampFor(record) };
            results_.push_back(PreparedCatalogEnvironment{
                .assetGuid = assetGuid,
                .cancelled = true,
                .diagnostic = std::string(CancelledDiagnostic),
            });
            if (log_) log_->warning("Asset Cook",
                "HDRI environment preparation cancelled: " + record.sourcePath);
            return true;
        }
        if (const auto active = active_.find(assetGuid); active != active_.end()) {
            running = active->second;
        }
    }
    if (!running) return false;
    running->cancel();
    return true;
}

bool AssetEnvironmentPreparationService::cancelled(AssetGuid assetGuid) const {
    std::lock_guard lock(mutex_);
    return cancelled_.contains(assetGuid);
}

void AssetEnvironmentPreparationService::resume(AssetGuid assetGuid) {
    std::lock_guard lock(mutex_);
    cancelled_.erase(assetGuid);
}

AssetEnvironmentPreparationService::SourceStamp
AssetEnvironmentPreparationService::stampFor(
    const AssetCatalogRecord& record) const {
    SourceStamp stamp;
    const AssetRoot* const root = findAssetRoot(roots_, record.assetRoot);
    if (root == nullptr && !(record.assetRoot.empty() && roots_.size() == 1)) {
        return stamp;
    }
    const std::filesystem::path& base = root ? root->path : roots_.front().path;
    std::error_code error;
    stamp.sourceTime = std::filesystem::last_write_time(
        base / record.sourcePath, error);
    stamp.sourceSize = std::filesystem::file_size(base / record.sourcePath, error);
    stamp.metadataTime = std::filesystem::last_write_time(
        base / record.metadataPath, error);
    stamp.metadataSize = std::filesystem::file_size(
        base / record.metadataPath, error);
    return stamp;
}

void AssetEnvironmentPreparationService::concludeCancelled(
    const AssetCatalogRecord& record, const SourceStamp& stamp,
    PreparedCatalogEnvironment& result) {
    result.succeeded = false;
    result.cancelled = true;
    result.artifact.reset();
    result.product.reset();
    result.gpuResidentBytes = 0;
    result.diagnostic = std::string(CancelledDiagnostic);
    if (log_) log_->warning("Asset Cook",
        "HDRI environment preparation cancelled: " + record.sourcePath);
    std::lock_guard lock(mutex_);
    if (!shutdown_) cancelled_[record.guid] = CancelledCook{ record, stamp };
}

void AssetEnvironmentPreparationService::shutdown() noexcept {
    {
        std::lock_guard lock(mutex_);
        if (shutdown_) return;
        shutdown_ = true;
        alive_->store(false, std::memory_order_release);
        requests_.clear();
        pending_.clear();
    }
    stop_.request_stop();
    // Waits for the preparation in progress, then for the cooks in flight:
    // their continuations finish (a cancelled cook reports cancellation).
    strand_->waitIdle();
    std::unique_lock lock(mutex_);
    cooksIdle_.wait(lock, [this] { return cooksInFlight_ == 0; });
}

struct AssetEnvironmentPreparationService::CookState {
    AssetCatalogRecord record;
    bool usedReceipt = false;
    std::shared_ptr<PreparedAssetCook> prepared;
};

// Phase 1, on the strand. Returns null when `result` is already final.
std::shared_ptr<AssetEnvironmentPreparationService::CookState>
AssetEnvironmentPreparationService::prepareCook(
    const AssetCatalogRecord& record, std::stop_token stopToken,
    PreparedCatalogEnvironment& result) {
    try {
        const std::filesystem::path& recordRoot = assetRootPathFor(roots_, record);
        const auto sourcePath = recordRoot / record.sourcePath;
        const auto metadataPath = recordRoot / record.metadataPath;
        if (!isInsideRoot(recordRoot, sourcePath) ||
            !isInsideRoot(recordRoot, metadataPath)) {
            throw std::runtime_error("Environment paths escape the asset root.");
        }
        const AssetMetadataReadResult metadata = readAssetMetadata(metadataPath);
        if (!metadata.metadata || metadata.hasErrors() ||
            metadata.metadata->assetGuid != record.guid) {
            throw std::runtime_error(
                "Environment metadata is invalid or changed identity.");
        }
        std::vector<CookDiagnostic> receiptDiagnostics;
        std::optional<PreparedAssetCook> warm = tryPrepareAssetCookFromReceipt(
            importers_, *cache_, recordRoot, record.sourcePath,
            *metadata.metadata, target_,
            std::string(kEditorEnvironmentCookFeatureVersion),
            receiptDiagnostics);
        PreparedAssetCook prepared = warm
            ? std::move(*warm)
            : prepareAssetCook(importers_, recordRoot, record.sourcePath,
                *metadata.metadata, target_,
                std::string(kEditorEnvironmentCookFeatureVersion), stopToken);
        if (!prepared.valid()) {
            throw std::runtime_error(failureMessage(
                "Environment cook preparation failed", prepared.diagnostics));
        }
        auto sharedPrepared = std::make_shared<PreparedAssetCook>(
            std::move(prepared));
        auto state = std::make_shared<CookState>();
        state->record = record;
        state->usedReceipt = warm.has_value();
        state->prepared = std::move(sharedPrepared);
        return state;
    }
    catch (const std::exception& exception) {
        result.diagnostic = exception.what();
    }
    return nullptr;
}

// Phase 2, the cook's continuation (M7R R5b.2: it replaced the blocking
// future get).
void AssetEnvironmentPreparationService::finishCook(const CookState& state,
    const DdcRequestResult& cooked, PreparedCatalogEnvironment& result) {
    const AssetCatalogRecord& record = state.record;
    const bool warm = state.usedReceipt;
    const std::shared_ptr<PreparedAssetCook>& sharedPrepared = state.prepared;
    try {
        if ((cooked.status != DdcRequestStatus::Built &&
             cooked.status != DdcRequestStatus::CacheHit) || !cooked.blob) {
            throw std::runtime_error(failureMessage(
                "Environment cook failed", cooked.diagnostics));
        }
        if (!warm) {
            (void)storePreparedCookReceipt(
                *cache_, record.sourcePath, *sharedPrepared);
        }
        CookedArtifactReadResult artifact = readCookedArtifact(
            cooked.blob->bytes, cooked.blob->artifactHash);
        if (!artifact.valid() || artifact.artifact->assetGuid != record.guid) {
            throw std::runtime_error("Environment artifact validation failed.");
        }
        CookedEnvironmentReadResult product =
            readCookedEnvironmentProduct(*artifact.artifact);
        if (!product.valid()) {
            throw std::runtime_error(
                "Environment runtime product validation failed.");
        }
        result.gpuResidentBytes = residentBytes(*product.data);
        result.artifact = std::make_shared<CookedArtifact>(
            std::move(*artifact.artifact));
        result.product = std::make_shared<CookedEnvironmentProductData>(
            std::move(*product.data));
        result.succeeded = true;
    }
    catch (const std::exception& exception) {
        result.diagnostic = exception.what();
    }
}

void AssetEnvironmentPreparationService::runNext() {
    AssetCatalogRecord record;
    // This request's own stop: the service's shutdown, or the user's Cancel.
    const auto stop = std::make_shared<AssetRequestStop>(stop_.get_token());
    {
        std::lock_guard lock(mutex_);
        if (shutdown_ || requests_.empty()) return;
        record = std::move(requests_.front());
        requests_.pop_front();
        // In the same step as leaving the queue, so cancel() always finds
        // a pending request either queued or active.
        active_[record.guid] = stop;
    }
    const std::stop_token stopToken = stop->token();
    const SourceStamp stamp = stampFor(record);
    std::shared_ptr<AssetActivityScope> activity = beginAssetActivity(activity_,
        AssetActivityKind::EnvironmentCook, record.sourcePath, "prepare",
        "Reading the environment source");
    activity->setCancel([stop] { stop->cancel(); },
        [this, alive = alive_, guid = record.guid] {
            if (alive->load(std::memory_order_acquire)) resume(guid);
        });
    // Reports the outcome; a user cancel wins over whatever the cook
    // returned (a finished cook stays in the DDC for a later Retry).
    const auto conclude = [this, activity, stop, stopToken, stamp](
        const AssetCatalogRecord& source, PreparedCatalogEnvironment& done) {
        if (stop->cancelled()) {
            concludeCancelled(source, stamp, done);
            activity->cancel("Cancelled.");
        }
        else if (stopToken.stop_requested()) activity->cancel("Editor shutdown.");
        else if (!done.succeeded) activity->fail(done.diagnostic);
        else activity->succeed();
    };
    PreparedCatalogEnvironment result{ .assetGuid = record.guid };
    std::shared_ptr<CookState> state = prepareCook(record, stopToken, result);
    if (!state) {
        conclude(record, result);
        publish(record, std::move(result));
        return;
    }
    state->prepared->context.progress = activity->cookObserver();
    {
        std::lock_guard lock(mutex_);
        ++cooksInFlight_;
    }
    const auto finished = [this, state, activity, conclude](const DdcRequestResult& cooked) {
        PreparedCatalogEnvironment completed{ .assetGuid = state->record.guid };
        activity->stage("validate", cooked.status == DdcRequestStatus::CacheHit
            ? "Loading the cached environment" : "Validating the cooked environment");
        finishCook(*state, cooked, completed);
        conclude(state->record, completed);
        publish(state->record, std::move(completed));
        std::lock_guard lock(mutex_);
        --cooksInFlight_;
        cooksIdle_.notify_all();
    };
    try {
        // The strand moves on; the cook (a DDC task) finishes this request
        // through its continuation.
        (void)requestPreparedCook(*cache_, state->prepared, stopToken, finished);
    }
    catch (const std::exception& exception) {
        finished(DdcRequestResult{
            .status = DdcRequestStatus::Failed,
            .diagnostics = { CookDiagnostic{
                .code = "ENVIRONMENT_COOK_REQUEST",
                .message = exception.what(),
            } },
        });
    }
}

void AssetEnvironmentPreparationService::publish(
    const AssetCatalogRecord& record, PreparedCatalogEnvironment result) {
    std::lock_guard lock(mutex_);
    pending_.erase(record.guid);
    active_.erase(record.guid);
    if (!shutdown_) results_.push_back(std::move(result));
}

} // namespace Iridium
