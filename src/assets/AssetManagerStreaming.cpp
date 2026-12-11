// M7.9.3c/d: the AssetManager's per-tick texture work. Staged revisions
// (new textures of a resident model's next revision, uploaded hidden, then
// one swap) and progressive levels (finer mips of first publications), under
// one byte and CPU-time budget.
#include "assets/AssetManager.h"

#include "core/types/TextureTypes.h"
#include "material/MaterialTextureCompatibility.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <stdexcept>
#include <utility>

namespace Iridium {

    namespace {

        TextureDesc cookedViewDesc(const CookedModelTextureView& view,
            const SamplerDesc& sampler = {}) {
            return TextureDesc{
                .width = view.manifest.width,
                .height = view.manifest.height,
                .format = view.manifest.storageFormat,
                .mipLevels = static_cast<uint32_t>(view.manifest.mips.size()),
                .sampler = sampler,
            };
        }

        // The distinct (texture view, sampler) pairs a product's materials
        // bind, in the order a load acquires them.
        std::vector<std::pair<uint32_t, SamplerDesc>> textureRequests(
            const CookedModelProductData& product) {
            std::vector<std::pair<uint32_t, SamplerDesc>> requests;
            for (const CookedModelMaterial& material : product.materials) {
                for (const CookedModelTextureBinding& cooked : material.textureBindings) {
                    const CompiledTextureOperation& operation =
                        material.compiled.textureOperations.at(cooked.operationIndex);
                    const CookedModelTextureView& view =
                        product.textureViews.at(cooked.textureViewIndex);
                    const MaterialTextureCompatibilityPlan plan =
                        planMaterialTextureCompatibility(operation.sampler,
                            view.manifest.width, view.manifest.height);
                    const std::pair<uint32_t, SamplerDesc> request{
                        cooked.textureViewIndex, plan.sampler };
                    if (std::ranges::find(requests, request) == requests.end())
                        requests.push_back(request);
                }
            }
            return requests;
        }

    } // namespace

    ModelUploadEstimate estimateModelUpload(
        const CookedModelProductData& product, uint32_t tailMaxDimension) {
        ModelUploadEstimate estimate;
        estimate.geometryBytes =
            product.vertices.size() * sizeof(Vertex) +
            product.indices.size() * sizeof(uint32_t) +
            product.materials.size() * sizeof(PackedGpuMaterial);
        for (const CookedModelTextureView& view : product.textureViews) {
            const TextureDesc desc = cookedViewDesc(view);
            const uint64_t size = view.payload.size();
            estimate.textureBytes += size;
            estimate.textureTailBytes += size -
                textureLevelRangeDataSize(desc, 0,
                    progressiveTextureTailLevel(desc, tailMaxDimension));
        }
        return estimate;
    }

    void AssetManager::cancelStagedRevision(AssetGuid assetGuid) {
        const auto staged = std::ranges::find(stagedRevisions_, assetGuid,
            &StagedRevision::assetGuid);
        if (staged == stagedRevisions_.end()) return;
        const std::vector<TextureHandle> references = std::move(staged->references);
        stagedRevisions_.erase(staged);
        releaseModelTextures(references);
    }

    std::shared_ptr<ModelAsset> AssetManager::stageSelfContainedModelRevision(
        std::shared_ptr<const CookedArtifact> artifact,
        std::shared_ptr<const CookedModelProductData> product) {
        if (!artifact || !product) {
            throw std::invalid_argument("A staged model revision needs its artifact and product.");
        }
        const AssetGuid assetGuid = artifact->assetGuid;
        const auto resident = cookedModelCache.find(assetGuid);
        if (resident == cookedModelCache.end()) {
            // A first publication: nothing to keep on screen.
            return loadSelfContainedModelFromCookedProduct(*artifact, *product);
        }
        cancelStagedRevision(assetGuid);
        std::shared_ptr<ModelAsset> model = resident->second;
        if (model->artifactCookKey == artifact->cookKey) return model;

        // Reuse every texture already resident; the rest upload staged.
        StagedRevision staged{
            .assetGuid = assetGuid,
            .artifact = artifact,
            .product = product,
        };
        try {
            for (const auto& request : textureRequests(*product)) {
                const CookedModelTextureView& view =
                    product->textureViews.at(request.first);
                const auto [first, last] = sharedTexturesByView_.equal_range(view.viewKey);
                const bool shared = std::any_of(first, last, [&](const auto& entry) {
                    return sharedTextures_.at(entry.second).sampler == request.second;
                });
                if (shared) {
                    staged.references.push_back(
                        acquireSharedTexture(view, request.second, false).texture);
                } else {
                    staged.pending.push_back(request);
                }
            }
        } catch (...) {
            releaseModelTextures(staged.references);
            throw;
        }
        if (staged.pending.empty()) {
            // Nothing to upload ahead: swap now (geometry and materials only).
            try {
                model = replaceResidentModel(*artifact, *product);
            } catch (...) {
                releaseModelTextures(staged.references);
                throw;
            }
            releaseModelTextures(staged.references);
            return model;
        }
        stagedRevisions_.push_back(std::move(staged));
        return model;
    }

    TextureStreamingTick AssetManager::streamTextures(
        const TextureStreamingBudget& budget) {
        const auto start = std::chrono::steady_clock::now();
        const auto elapsedMilliseconds = [start] {
            return std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
        };
        TextureStreamingTick tick;
        uint32_t uploads = 0;
        // The first upload of a tick always goes.
        const auto withinBudget = [&](uint64_t size) {
            return uploads == 0 ||
                (tick.uploadedBytes + size <= budget.bytes &&
                    elapsedMilliseconds() < budget.cpuMilliseconds);
        };
        const auto fail = [this, &tick](StagedRevision& staged, std::string diagnostic) {
            stagedRevisionFailures_.push_back({ staged.assetGuid,
                staged.artifact->cookKey, std::move(diagnostic) });
            releaseModelTextures(staged.references);
            staged.references.clear();
            ++tick.revisionsFailed;
        };
        const auto diagnosticOf = [](std::exception_ptr error) -> std::string {
            try { std::rethrow_exception(error); }
            catch (const std::exception& exception) { return exception.what(); }
            catch (...) { return "Staged model revision failed without a diagnostic."; }
        };

        // 1. Staged revisions, oldest first. A revision whose textures all
        // went in an earlier tick swaps now, so this frame waits on no
        // texture of its own.
        bool budgetSpent = false;
        for (size_t index = 0; index < stagedRevisions_.size();) {
            StagedRevision& staged = stagedRevisions_[index];
            if (staged.ready) {
                StagedRevision swapping = std::move(staged);
                stagedRevisions_.erase(stagedRevisions_.begin() +
                    static_cast<std::ptrdiff_t>(index));
                try {
                    (void)replaceResidentModel(*swapping.artifact, *swapping.product);
                    releaseModelTextures(swapping.references);
                    ++tick.revisionsSwapped;
                } catch (...) {
                    fail(swapping, diagnosticOf(std::current_exception()));
                }
                continue;
            }
            bool failed = false;
            while (!budgetSpent && !staged.pending.empty()) {
                const auto [viewIndex, sampler] = staged.pending.front();
                const CookedModelTextureView& view =
                    staged.product->textureViews.at(viewIndex);
                const uint64_t size = view.payload.size();
                if (!withinBudget(size)) {
                    budgetSpent = true;
                    break;
                }
                try {
                    staged.references.push_back(
                        acquireSharedTexture(view, sampler, false).texture);
                } catch (...) {
                    fail(staged, diagnosticOf(std::current_exception()));
                    failed = true;
                    break;
                }
                staged.pending.erase(staged.pending.begin());
                tick.uploadedBytes += size;
                tick.stagedBytes += size;
                ++tick.stagedTextures;
                ++uploads;
            }
            if (failed) {
                stagedRevisions_.erase(stagedRevisions_.begin() +
                    static_cast<std::ptrdiff_t>(index));
                continue;
            }
            staged.ready = staged.pending.empty();
            ++index;
        }

        // 2. Progressive levels: the coarsest pending level first; among
        // equals, the oldest stream.
        while (!budgetSpent && !textureStreams_.empty()) {
            const auto next = std::ranges::max_element(textureStreams_, {},
                &TextureStream::firstUploadedLevel);
            const uint32_t level = next->firstUploadedLevel - 1;
            const uint64_t offset = textureLevelRangeDataSize(next->desc, 0, level);
            const uint64_t size = textureLevelRangeDataSize(next->desc, level, 1);
            if (!withinBudget(size)) break;
            try {
                renderBackend->uploadTextureLevels(next->texture, level,
                    std::span(next->levels).subspan(static_cast<size_t>(offset),
                        static_cast<size_t>(size)));
            } catch (...) {
                // The texture keeps its resident levels.
                ++tick.failed;
                textureStreams_.erase(next);
                continue;
            }
            tick.uploadedBytes += size;
            ++tick.levelsUploaded;
            ++uploads;
            next->firstUploadedLevel = level;
            next->levels.resize(static_cast<size_t>(offset));
            if (level == 0) {
                ++tick.texturesCompleted;
                textureStreams_.erase(next);
            }
        }

        tick.pendingTextures = static_cast<uint32_t>(textureStreams_.size());
        for (const TextureStream& stream : textureStreams_)
            tick.pendingBytes += stream.levels.size();
        tick.pendingRevisions = static_cast<uint32_t>(stagedRevisions_.size());
        tick.cpuMilliseconds = elapsedMilliseconds();
        return tick;
    }

} // namespace Iridium
