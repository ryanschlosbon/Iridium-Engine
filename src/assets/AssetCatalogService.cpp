#include "assets/AssetCatalogService.h"
#include "core/EngineLog.h"
#include "core/tasks/TaskSystem.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace Iridium {

    namespace {

        const char* jobKindName(
            AssetCatalogJobKind kind) {
            switch (kind) {
            case AssetCatalogJobKind::Import:
                return "Import";
            case AssetCatalogJobKind::Refresh:
                return "Refresh";
            case AssetCatalogJobKind::UpdateSettings:
                return "Update settings";
            case AssetCatalogJobKind::CreateFolder:
                return "Create folder";
            case AssetCatalogJobKind::RenameFolder:
                return "Rename folder";
            case AssetCatalogJobKind::DeleteFolder:
                return "Delete folder";
            case AssetCatalogJobKind::MoveFolder:
                return "Move folder";
            case AssetCatalogJobKind::MoveAsset:
                return "Move asset";
            case AssetCatalogJobKind::RenameAsset:
                return "Rename asset";
            case AssetCatalogJobKind::DeleteAsset:
                return "Delete asset";
            }
            return "Asset operation";
        }

        std::string jobLabel(
            uint64_t serial,
            AssetCatalogJobKind kind) {
            return std::string(
                jobKindName(kind)) +
                " #" +
                std::to_string(serial);
        }

    } // namespace

    AssetCatalogService::AssetCatalogService(
        Tasks::TaskSystem& tasks,
        AssetCatalog* catalog,
        std::vector<AssetRoot> roots,
        EngineLog* log)
        : AssetCatalogService(
            tasks, catalog, std::move(roots),
            createStandardAssetImporterRegistry(),
            log) {}

    AssetCatalogService::AssetCatalogService(
        Tasks::TaskSystem& tasks,
        AssetCatalog* catalog,
        std::vector<AssetRoot> roots,
        ImporterRegistry importers,
        EngineLog* log)
        : tasks_(tasks),
          catalog_(catalog),
          roots_(std::move(roots)),
          contentOperations_(roots_),
          importers_(std::move(importers)),
          log_(log) {
        if (!catalog_ || roots_.empty()) {
            throw std::invalid_argument(
                "Asset catalog service requires a catalog and asset roots.");
        }
        strand_ = std::make_unique<Tasks::FunctionStrand>(tasks_,
            Tasks::TaskPriority::Background, "asset.catalog.job");
    }

    AssetCatalogService::~AssetCatalogService() {
        shutdown();
    }

    uint64_t AssetCatalogService::requestImport(
        std::filesystem::path sourcePath,
        std::string rootId,
        std::filesystem::path
            destinationDirectory) {
        std::unique_lock lock(mutex_);
        if (shutdown_) {
            throw std::logic_error(
                "Cannot import after asset catalog service shutdown.");
        }
        if (serial_ == UINT64_MAX) {
            throw std::overflow_error(
                "Asset catalog job serial is exhausted.");
        }
        const uint64_t serial = ++serial_;
        jobs_.push_back({
            .serial = serial,
            .kind = AssetCatalogJobKind::Import,
            .sourcePath = std::move(sourcePath),
            .destinationPath =
                std::move(destinationDirectory),
            .rootId = std::move(rootId),
        });
        if (activity_) {
            jobs_.back().activityId = activity_->queue(
                AssetActivityKind::Import,
                jobs_.back().sourcePath.generic_string());
        }
        if (log_) {
            log_->info(
                "Asset Import",
                jobLabel(
                    serial,
                    AssetCatalogJobKind::Import) +
                    " queued: " +
                    jobs_.back()
                        .sourcePath
                        .generic_string());
        }
        lock.unlock();
        schedule();
        return serial;
    }

    uint64_t AssetCatalogService::requestRefresh() {
        std::unique_lock lock(mutex_);
        if (shutdown_) {
            throw std::logic_error(
                "Cannot refresh after asset catalog service shutdown.");
        }
        const auto queued = std::ranges::find_if(
            jobs_, [](const Job& job) {
                return job.kind == AssetCatalogJobKind::Refresh;
            });
        if (queued != jobs_.end()) return queued->serial;
        if (serial_ == UINT64_MAX) {
            throw std::overflow_error(
                "Asset catalog job serial is exhausted.");
        }
        const uint64_t serial = ++serial_;
        jobs_.push_back({
            .serial = serial,
            .kind = AssetCatalogJobKind::Refresh,
        });
        lock.unlock();
        schedule();
        return serial;
    }

    uint64_t AssetCatalogService::requestUpdateSettings(
        AssetGuid assetGuid, nlohmann::json settings) {
        if (assetGuid.isNil() || !settings.is_object()) {
            throw std::invalid_argument(
                "Settings update requires a root GUID and settings object.");
        }
        std::unique_lock lock(mutex_);
        if (shutdown_) {
            throw std::logic_error(
                "Cannot update settings after asset catalog service shutdown.");
        }
        if (serial_ == UINT64_MAX) {
            throw std::overflow_error(
                "Asset catalog job serial is exhausted.");
        }
        const uint64_t serial = ++serial_;
        jobs_.push_back({
            .serial = serial,
            .kind = AssetCatalogJobKind::UpdateSettings,
            .assetGuid = assetGuid,
            .settings = std::move(settings),
        });
        lock.unlock();
        schedule();
        return serial;
    }

    uint64_t AssetCatalogService::enqueue(
        Job job) {
        std::unique_lock lock(mutex_);
        if (shutdown_) {
            throw std::logic_error(
                "Cannot mutate project content after asset catalog service shutdown.");
        }
        if (serial_ == UINT64_MAX) {
            throw std::overflow_error(
                "Asset catalog job serial is exhausted.");
        }
        job.serial = ++serial_;
        const uint64_t serial = job.serial;
        jobs_.push_back(std::move(job));
        lock.unlock();
        schedule();
        return serial;
    }

    uint64_t AssetCatalogService::requestCreateFolder(
        std::string rootId,
        std::filesystem::path parentDirectory,
        std::string name) {
        return enqueue({
            .kind = AssetCatalogJobKind::CreateFolder,
            .sourcePath = std::move(parentDirectory),
            .rootId = std::move(rootId),
            .name = std::move(name),
        });
    }

    uint64_t AssetCatalogService::requestRenameFolder(
        std::string rootId,
        std::filesystem::path directory,
        std::string name) {
        return enqueue({
            .kind = AssetCatalogJobKind::RenameFolder,
            .sourcePath = std::move(directory),
            .rootId = std::move(rootId),
            .name = std::move(name),
        });
    }

    uint64_t AssetCatalogService::requestDeleteFolder(
        std::string rootId,
        std::filesystem::path directory) {
        return enqueue({
            .kind = AssetCatalogJobKind::DeleteFolder,
            .sourcePath = std::move(directory),
            .rootId = std::move(rootId),
        });
    }

    uint64_t AssetCatalogService::requestMoveFolder(
        std::string rootId,
        std::filesystem::path directory,
        std::filesystem::path destinationDirectory) {
        return enqueue({
            .kind = AssetCatalogJobKind::MoveFolder,
            .sourcePath = std::move(directory),
            .destinationPath = std::move(destinationDirectory),
            .rootId = std::move(rootId),
        });
    }

    uint64_t AssetCatalogService::requestMoveAsset(
        AssetGuid assetGuid,
        std::filesystem::path destinationDirectory) {
        return enqueue({
            .kind = AssetCatalogJobKind::MoveAsset,
            .destinationPath =
                std::move(destinationDirectory),
            .assetGuid = assetGuid,
        });
    }

    uint64_t AssetCatalogService::requestRenameAsset(
        AssetGuid assetGuid,
        std::string name) {
        return enqueue({
            .kind = AssetCatalogJobKind::RenameAsset,
            .name = std::move(name),
            .assetGuid = assetGuid,
        });
    }

    uint64_t AssetCatalogService::requestDeleteAsset(
        AssetGuid assetGuid) {
        return enqueue({
            .kind = AssetCatalogJobKind::DeleteAsset,
            .assetGuid = assetGuid,
        });
    }

    std::vector<AssetCatalogJobResult>
        AssetCatalogService::takeResults() {
        std::lock_guard lock(mutex_);
        std::vector<AssetCatalogJobResult> result;
        result.swap(results_);
        return result;
    }

    bool AssetCatalogService::busy() const {
        std::lock_guard lock(mutex_);
        return active_ || !jobs_.empty();
    }

    void AssetCatalogService::shutdown() noexcept {
        std::vector<Job> cancelled;
        {
            std::lock_guard lock(mutex_);
            if (shutdown_) return;
            shutdown_ = true;
            cancelled.assign(
                std::make_move_iterator(
                    jobs_.begin()),
                std::make_move_iterator(
                    jobs_.end()));
            jobs_.clear();
        }
        if (activity_) {
            for (const Job& job : cancelled) {
                if (job.activityId != 0) {
                    activity_->finish(job.activityId,
                        AssetActivityState::Cancelled, "Editor shutdown.");
                }
            }
        }
        stop_.request_stop();
        if (log_) {
            for (const Job& job :
                cancelled) {
                log_->warning(
                    "Asset Import",
                    jobLabel(
                        job.serial,
                        job.kind) +
                        " cancelled during editor shutdown.");
            }
        }
        // Waits for the running job; queued strand items find no job.
        strand_->waitIdle();
    }

    bool AssetCatalogService::sourceBelongsToRoot(
        const std::filesystem::path& source) const {
        std::error_code error;
        const auto canonicalSource =
            std::filesystem::weakly_canonical(source, error);
        if (error) return false;
        for (const AssetRoot& root : roots_) {
            const auto canonicalRoot =
                std::filesystem::weakly_canonical(root.path, error);
            if (error) {
                error.clear();
                continue;
            }
            const auto relative = std::filesystem::relative(
                canonicalSource, canonicalRoot, error);
            if (!error && !relative.empty() &&
                !relative.generic_string().starts_with("..")) {
                return true;
            }
            error.clear();
        }
        return false;
    }

    AssetCatalogRecord
        AssetCatalogService::readyRootRecord(
            AssetGuid guid) const {
        const std::vector<AssetCatalogRecord>
            records = catalog_->recordsForGuid(guid);
        const auto found = std::ranges::find_if(
            records,
            [](const AssetCatalogRecord& record) {
                return !record.parentGuid &&
                    record.status ==
                        AssetCatalogStatus::Ready;
            });
        if (found == records.end()) {
            throw std::runtime_error(
                "Project mutation target is not a ready root asset.");
        }
        return *found;
    }

    AssetCatalogJobResult AssetCatalogService::execute(
        const Job& job,
        std::stop_token stopToken,
        AssetActivityScope& activity) {
        AssetCatalogJobResult result{
            .serial = job.serial,
            .kind = job.kind,
            .sourcePath = job.sourcePath,
        };
        std::optional<std::filesystem::path>
            copiedPackage;
        try {
            if (job.kind == AssetCatalogJobKind::Import) {
                const bool alreadyInProject =
                    sourceBelongsToRoot(
                        job.sourcePath);
                activity.stage("copy", alreadyInProject
                    ? "Registering the source in place"
                    : "Copying the source package into the asset root");
                const AssetContentMutationResult
                    staged =
                        contentOperations_
                            .importAsset(
                                job.rootId.empty()
                                    ? "project"
                                    : job.rootId,
                                job.destinationPath,
                                job.sourcePath,
                                stopToken);
                if (!staged.succeeded()) {
                    throw std::runtime_error(
                        staged.diagnostic);
                }
                if (!alreadyInProject) {
                    copiedPackage =
                        staged.path
                            .parent_path();
                    if (log_) {
                        log_->info(
                            "Asset Import",
                            jobLabel(
                                job.serial,
                                job.kind) +
                                " copied source package into the project; discovering metadata.");
                    }
                }
                activity.stage("discover",
                    "Reading the source and writing import metadata");
                const AssetImportResult imported =
                    importAssetSource(
                        staged.path,
                        importers_,
                        stopToken);
                result.sourcePath = imported.sourcePath;
                result.assetGuid = imported.metadata.assetGuid;
            }
            else if (job.kind ==
                AssetCatalogJobKind::UpdateSettings) {
                const std::vector<AssetCatalogRecord>
                    records =
                        catalog_->recordsForGuid(
                            job.assetGuid);
                const auto rootRecord =
                    std::ranges::find_if(
                        records,
                        [](const AssetCatalogRecord&
                            record) {
                            return !record.parentGuid &&
                                record.status ==
                                    AssetCatalogStatus::Ready;
                        });
                if (rootRecord == records.end()) {
                    throw std::runtime_error(
                        "Settings target is not a ready root asset.");
                }
                const auto assetRoot =
                    std::ranges::find_if(
                        roots_,
                        [&rootRecord](
                            const AssetRoot& root) {
                            return root.id ==
                                rootRecord->assetRoot;
                        });
                if (assetRoot == roots_.end()) {
                    throw std::runtime_error(
                        "Settings target uses an unknown asset root.");
                }
                const std::filesystem::path
                    sourcePath =
                        assetRoot->path /
                        rootRecord->sourcePath;
                activity.stage("settings",
                    "Writing import settings");
                const AssetImportResult imported =
                    updateAssetImportSettings(
                        sourcePath, importers_,
                        job.settings,
                        stopToken);
                result.sourcePath =
                    imported.sourcePath;
                result.assetGuid =
                    imported.metadata.assetGuid;
            }
            else if (job.kind ==
                AssetCatalogJobKind::CreateFolder) {
                const AssetContentMutationResult mutation =
                    contentOperations_.createFolder(
                        job.rootId, job.sourcePath,
                        job.name);
                if (!mutation.succeeded()) {
                    throw std::runtime_error(
                        mutation.diagnostic);
                }
                result.sourcePath = mutation.path;
            }
            else if (job.kind ==
                AssetCatalogJobKind::RenameFolder) {
                const AssetContentMutationResult mutation =
                    contentOperations_.renameFolder(
                        job.rootId, job.sourcePath,
                        job.name);
                if (!mutation.succeeded()) {
                    throw std::runtime_error(
                        mutation.diagnostic);
                }
                result.sourcePath = mutation.path;
            }
            else if (job.kind ==
                AssetCatalogJobKind::DeleteFolder) {
                const AssetContentMutationResult mutation =
                    contentOperations_.deleteFolder(
                        job.rootId, job.sourcePath);
                if (!mutation.succeeded()) {
                    throw std::runtime_error(
                        mutation.diagnostic);
                }
                result.sourcePath =
                    mutation.previousPath;
            }
            else if (job.kind ==
                AssetCatalogJobKind::MoveFolder) {
                const AssetContentMutationResult mutation =
                    contentOperations_.moveFolder(job.rootId,
                        job.sourcePath, job.destinationPath);
                if (!mutation.succeeded()) {
                    throw std::runtime_error(mutation.diagnostic);
                }
                result.sourcePath = mutation.path;
            }
            else if (job.kind ==
                AssetCatalogJobKind::MoveAsset) {
                const AssetCatalogRecord record =
                    readyRootRecord(job.assetGuid);
                const AssetContentMutationResult mutation =
                    contentOperations_.moveAsset(
                        record,
                        job.destinationPath);
                if (!mutation.succeeded()) {
                    throw std::runtime_error(
                        mutation.diagnostic);
                }
                result.sourcePath = mutation.path;
                result.assetGuid = record.guid;
            }
            else if (job.kind ==
                AssetCatalogJobKind::RenameAsset) {
                const AssetCatalogRecord record =
                    readyRootRecord(job.assetGuid);
                const AssetContentMutationResult mutation =
                    contentOperations_.renameAsset(
                        record, job.name);
                if (!mutation.succeeded()) {
                    throw std::runtime_error(
                        mutation.diagnostic);
                }
                result.sourcePath = mutation.path;
                result.assetGuid = record.guid;
            }
            else if (job.kind ==
                AssetCatalogJobKind::DeleteAsset) {
                const AssetCatalogRecord record =
                    readyRootRecord(job.assetGuid);
                const AssetContentMutationResult mutation =
                    contentOperations_.deleteAsset(
                        record);
                if (!mutation.succeeded()) {
                    throw std::runtime_error(
                        mutation.diagnostic);
                }
                result.sourcePath =
                    mutation.previousPath;
                result.assetGuid = record.guid;
            }
            activity.stage("catalog",
                "Rebuilding the asset catalog");
            const AssetDiscoveryResult discovery =
                discoverAssetRoots(roots_);
            // The SQLite transaction runs on the pinned I/O thread (M7R
            // R5b.2, ADR-0015); this job waits for it without running work.
            std::exception_ptr rebuildFailure;
            bool rebuilt = false;
            const bool ran = tasks_.runOnPinnedIo([&] {
                try {
                    catalog_->rebuild(
                        discovery.records,
                        discovery.sourceDirectories);
                    rebuilt = true;
                }
                catch (...) {
                    rebuildFailure = std::current_exception();
                }
            }, "asset.catalog.rebuild");
            if (rebuildFailure) {
                std::rethrow_exception(rebuildFailure);
            }
            if (!ran || !rebuilt) {
                throw std::runtime_error(
                    "Catalog rebuild was cancelled by shutdown.");
            }
            result.recordCount = discovery.records.size();
            if (discovery.hasErrors()) {
                result.diagnostic =
                    "Catalog rebuilt with discovery errors; inspect asset status.";
            }
            result.succeeded = true;
        }
        catch (const std::exception& exception) {
            result.cancelled =
                stopToken.stop_requested();
            result.diagnostic = exception.what();
            if (copiedPackage &&
                !result.assetGuid) {
                std::error_code ignored;
                std::filesystem::remove_all(
                    *copiedPackage, ignored);
            }
        }
        return result;
    }

    void AssetCatalogService::runNextJob() {
        Job job;
        {
            std::lock_guard lock(mutex_);
            if (shutdown_ || jobs_.empty()) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            active_ = true;
        }
        const std::stop_token stopToken = stop_.get_token();
        if (log_) {
            log_->info(
                job.kind ==
                        AssetCatalogJobKind::Import
                    ? "Asset Import"
                    : "Asset Catalog",
                jobLabel(
                    job.serial,
                    job.kind) +
                    " started.");
        }
        std::shared_ptr<AssetActivityScope> activity;
        if (job.activityId != 0) {
            activity = std::make_shared<AssetActivityScope>(
                activity_, job.activityId);
            activity_->start(job.activityId, "copy");
        }
        else if (activity_ &&
            (job.kind == AssetCatalogJobKind::UpdateSettings ||
             job.kind == AssetCatalogJobKind::Refresh)) {
            std::string source;
            if (job.kind == AssetCatalogJobKind::UpdateSettings) {
                try {
                    source = readyRootRecord(job.assetGuid).sourcePath;
                }
                catch (const std::exception&) {}
            }
            activity = beginAssetActivity(activity_,
                job.kind == AssetCatalogJobKind::Refresh
                    ? AssetActivityKind::CatalogRefresh
                    : AssetActivityKind::ImportSettings,
                source,
                job.kind == AssetCatalogJobKind::Refresh
                    ? "catalog" : "settings");
        }
        else {
            activity = std::make_shared<AssetActivityScope>(nullptr, 0);
        }
        AssetCatalogJobResult result =
            execute(job, stopToken, *activity);
        if (result.cancelled) activity->cancel(result.diagnostic);
        else if (!result.succeeded) activity->fail(result.diagnostic);
        else activity->succeed();
        if (log_) {
            const std::string category =
                job.kind ==
                        AssetCatalogJobKind::Import
                    ? "Asset Import"
                    : "Asset Catalog";
            std::string message =
                jobLabel(
                    job.serial,
                    job.kind);
            if (result.cancelled) {
                log_->warning(
                    category,
                    message +
                        " cancelled.");
            }
            else if (!result.succeeded) {
                log_->error(
                    category,
                    message +
                        " failed: " +
                        result.diagnostic);
            }
            else {
                message +=
                    " completed";
                if (!result.sourcePath
                        .empty()) {
                    message += ": " +
                        result.sourcePath
                            .generic_string();
                }
                if (!result.diagnostic
                        .empty()) {
                    message +=
                        " (" +
                        result.diagnostic +
                        ')';
                }
                log_->info(
                    category,
                    std::move(message));
            }
        }
        {
            std::lock_guard lock(mutex_);
            active_ = false;
            results_.push_back(std::move(result));
        }
    }

    void AssetCatalogService::schedule() {
        // One strand item per queued job; each runs the oldest job, so jobs
        // keep their FIFO order (M7R R5b.2). Posted outside mutex_.
        (void)strand_->post([this] { runNextJob(); });
    }

} // namespace Iridium
