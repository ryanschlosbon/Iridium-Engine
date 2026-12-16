#include "assets/color/ColorLutPreparationService.h"

#include "assets/AssetImport.h"
#include "assets/AssetMetadata.h"
#include "assets/color/ColorLutProduct.h"
#include "assets/cooker/CookReceipt.h"
#include "core/tasks/TaskSystem.h"

#include <stdexcept>

namespace Iridium {

    namespace {

        constexpr const char* CookerFeature = "color-lut-v1";

        std::string firstError(std::string prefix, const std::vector<CookDiagnostic>& diagnostics) {
            for (const CookDiagnostic& d : diagnostics)
                if (d.severity == CookDiagnosticSeverity::Error)
                    return prefix + ": " + d.code + " " + d.message;
            return prefix;
        }

    } // namespace

    ColorLutPreparationService::ColorLutPreparationService(Tasks::TaskSystem& tasks,
        std::vector<AssetRoot> roots, std::shared_ptr<LocalDerivedDataCache> cache,
        CookTarget target)
        : roots_(std::move(roots)), cache_(std::move(cache)), target_(std::move(target)),
          importers_(createStandardAssetImporterRegistry()) {
        if (roots_.empty() || !cache_)
            throw std::invalid_argument("Look LUT preparation requires an asset root and DDC.");
        strand_ = std::make_unique<Tasks::FunctionStrand>(tasks,
            Tasks::TaskPriority::Background, "asset.color_lut.prepare");
    }

    ColorLutPreparationService::~ColorLutPreparationService() { shutdown(); }

    bool ColorLutPreparationService::request(const AssetCatalogRecord& record) {
        if (record.guid.isNil() || record.parentGuid || record.assetType != kColorLutAssetType ||
            record.status != AssetCatalogStatus::Ready)
            throw std::invalid_argument("Look LUT preparation requires one ready LUT asset.");
        {
            std::lock_guard lock(mutex_);
            if (shutdown_) throw std::logic_error("Look LUT preparation is shut down.");
            if (!pending_.insert(record.guid).second) return false;
            requests_.push_back(record);
        }
        (void)strand_->post([this] { runNext(); });
        return true;
    }

    std::vector<PreparedColorLut> ColorLutPreparationService::takeResults() {
        std::lock_guard lock(mutex_);
        std::vector<PreparedColorLut> result;
        result.swap(results_);
        return result;
    }

    bool ColorLutPreparationService::pending(AssetGuid assetGuid) const {
        std::lock_guard lock(mutex_);
        return pending_.contains(assetGuid);
    }

    void ColorLutPreparationService::shutdown() noexcept {
        {
            std::lock_guard lock(mutex_);
            if (shutdown_) return;
            shutdown_ = true;
            requests_.clear();
            pending_.clear();
        }
        stop_.request_stop();
        strand_->waitIdle();
        std::unique_lock lock(mutex_);
        cooksIdle_.wait(lock, [this] { return cooksInFlight_ == 0; });
    }

    void ColorLutPreparationService::runNext() {
        AssetCatalogRecord record;
        {
            std::lock_guard lock(mutex_);
            if (shutdown_ || requests_.empty()) return;
            record = std::move(requests_.front());
            requests_.pop_front();
        }
        const std::stop_token stopToken = stop_.get_token();
        std::shared_ptr<PreparedAssetCook> prepared;
        bool warm = false;
        try {
            const std::filesystem::path& root = assetRootPathFor(roots_, record);
            const AssetMetadataReadResult metadata = readAssetMetadata(root / record.metadataPath);
            if (!metadata.metadata || metadata.hasErrors() ||
                metadata.metadata->assetGuid != record.guid)
                throw std::runtime_error("Look LUT metadata is invalid or changed identity.");
            std::vector<CookDiagnostic> receiptDiagnostics;
            std::optional<PreparedAssetCook> receipt = tryPrepareAssetCookFromReceipt(
                importers_, *cache_, root, record.sourcePath, *metadata.metadata, target_,
                CookerFeature, receiptDiagnostics);
            warm = receipt.has_value();
            PreparedAssetCook cook = warm ? std::move(*receipt)
                : prepareAssetCook(importers_, root, record.sourcePath, *metadata.metadata,
                    target_, CookerFeature, stopToken);
            if (!cook.valid())
                throw std::runtime_error(firstError("Look LUT cook preparation failed",
                    cook.diagnostics));
            prepared = std::make_shared<PreparedAssetCook>(std::move(cook));
        } catch (const std::exception& exception) {
            publish({ .assetGuid = record.guid, .diagnostic = exception.what() });
            return;
        }
        {
            std::lock_guard lock(mutex_);
            ++cooksInFlight_;
        }
        const auto finished = [this, record, prepared, warm](const DdcRequestResult& cooked) {
            PreparedColorLut result{ .assetGuid = record.guid };
            try {
                if ((cooked.status != DdcRequestStatus::Built &&
                        cooked.status != DdcRequestStatus::CacheHit) || !cooked.blob)
                    throw std::runtime_error(firstError("Look LUT cook failed", cooked.diagnostics));
                if (!warm) (void)storePreparedCookReceipt(*cache_, record.sourcePath, *prepared);
                CookedArtifactReadResult artifact =
                    readCookedArtifact(cooked.blob->bytes, cooked.blob->artifactHash);
                if (!artifact.valid() || artifact.artifact->assetGuid != record.guid)
                    throw std::runtime_error("Look LUT artifact validation failed.");
                CookedColorLutReadResult product = readCookedColorLutProduct(*artifact.artifact);
                if (!product.valid())
                    throw std::runtime_error(firstError("Look LUT product invalid",
                        product.diagnostics));
                result.lut = std::make_shared<const Color::ColorLut>(std::move(*product.lut));
                result.succeeded = true;
            } catch (const std::exception& exception) {
                result.diagnostic = exception.what();
            }
            publish(std::move(result));
            std::lock_guard lock(mutex_);
            --cooksInFlight_;
            cooksIdle_.notify_all();
        };
        try {
            (void)requestPreparedCook(*cache_, prepared, stopToken, finished);
        } catch (const std::exception& exception) {
            finished(DdcRequestResult{ .status = DdcRequestStatus::Failed,
                .diagnostics = { CookDiagnostic{ .code = "COLOR_LUT_COOK_REQUEST",
                    .message = exception.what() } } });
        }
    }

    void ColorLutPreparationService::publish(PreparedColorLut result) {
        std::lock_guard lock(mutex_);
        pending_.erase(result.assetGuid);
        if (!shutdown_) results_.push_back(std::move(result));
    }

} // namespace Iridium
