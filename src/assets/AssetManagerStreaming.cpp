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
#include <thread>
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
            product.indices.size() * sizeof(uint32_t);
        estimate.materialBytes =
            product.materials.size() * sizeof(PackedGpuMaterial);
        for (const CookedModelTextureView& view : product.textureViews) {
            const TextureDesc desc = cookedViewDesc(view);
            const uint64_t size = view.payload.size();
            estimate.textureBytes += size;
            estimate.largestTextureBytes = std::max(estimate.largestTextureBytes, size);
            estimate.textureTailBytes += size -
                textureLevelRangeDataSize(desc, 0,
                    progressiveTextureTailLevel(desc, tailMaxDimension));
        }
        return estimate;
    }

    void AssetManager::StagedGeometryJob::run() noexcept {
        try {
            result = makeRuntimeModelCpuData(*product_, false, mode_);
            if (!result.valid())
                diagnostic = "Staged model geometry conversion failed.";
        } catch (const std::exception& exception) {
            diagnostic = exception.what();
        } catch (...) {
            diagnostic = "Staged model geometry conversion threw.";
        }
    }

    void AssetManager::discardStagedRevision(StagedRevision& staged) noexcept {
        try {
            releaseModelTextures(std::exchange(staged.references, {}));
            if (staged.partial) renderBackend->freeTexture(staged.partial->texture);
            staged.partial.reset();
            if (staged.geometry && !staged.geometry->arena.primitiveGeometry.empty())
                renderBackend->freeGeometryArena(staged.geometry->arena.primitiveGeometry);
            staged.geometry.reset();
        } catch (...) {
            // Backend release failures leave the resources to teardown.
        }
        if (staged.geometryJob && !staged.geometryJob->isComplete()) {
            try {
                backgroundJobs_.push_back(std::move(staged.geometryJob));
            } catch (...) {
                if (tasks_ != nullptr) tasks_->wait(*staged.geometryJob);
                else while (!staged.geometryJob->isComplete()) std::this_thread::yield();
            }
        }
        staged.geometryJob.reset();
    }

    void AssetManager::releaseCookedData(StagedRevision& staged) noexcept {
        if (tasks_ == nullptr) return;
        try {
            backgroundJobs_.reserve(backgroundJobs_.size() + 1);
            auto job = std::make_unique<CookedDataReleaseJob>(
                std::move(staged.artifact), std::move(staged.product));
            tasks_->submit(*job);
            backgroundJobs_.push_back(std::move(job));
        } catch (...) {
            // Released inline with the revision.
        }
    }

    void AssetManager::cancelStagedRevision(AssetGuid assetGuid) {
        const auto staged = std::ranges::find(stagedRevisions_, assetGuid,
            &StagedRevision::assetGuid);
        if (staged == stagedRevisions_.end()) return;
        discardStagedRevision(*staged);
        releaseCookedData(*staged);
        stagedRevisions_.erase(staged);
    }

    std::shared_ptr<ModelAsset> AssetManager::stageSelfContainedModelRevision(
        std::shared_ptr<const CookedArtifact> artifact,
        std::shared_ptr<const CookedModelProductData> product) {
        if (!artifact || !product) {
            throw std::invalid_argument("A staged model revision needs its artifact and product.");
        }
        const AssetGuid assetGuid = artifact->assetGuid;
        cancelStagedRevision(assetGuid);
        const auto resident = cookedModelCache.find(assetGuid);
        std::shared_ptr<ModelAsset> model;
        if (resident != cookedModelCache.end()) {
            model = resident->second;
            if (model->artifactCookKey == artifact->cookKey) return model;
        }

        // Reuse every texture already resident; the rest upload staged. A
        // progressive first publication stages none: its tails upload with
        // it and the rest stream (M7.9.3c). The geometry converts on a worker
        // meanwhile.
        const bool stageTextures = model != nullptr || !progressiveTextures_;
        StagedRevision staged{
            .assetGuid = assetGuid,
            .artifact = artifact,
            .product = product,
            // M7.9.4b: unchanged geometry keeps the resident arena.
            .reuseGeometry = model != nullptr && !model->geometryIdentity.empty() &&
                model->geometryIdentity == geometryIdentityOf(*artifact),
        };
        try {
            staged.geometryJob = std::make_unique<StagedGeometryJob>(product,
                runtimeTransparencyExecutionMode_);
            if (stageTextures) for (const auto& request : textureRequests(*product)) {
                const CookedModelTextureView& view =
                    product->textureViews.at(request.first);
                const auto [first, last] = sharedTexturesByView_.equal_range(view.viewKey);
                const bool shared = std::any_of(first, last, [&](const auto& entry) {
                    return sharedTextures_.at(entry.second).sampler == request.second;
                });
                if (shared) {
                    staged.references.push_back(acquireSharedTexture(view,
                        request.second, false, &staged.uploadTicket).texture);
                } else {
                    staged.pending.push_back(request);
                }
            }
            stagedRevisions_.reserve(stagedRevisions_.size() + 1);
        } catch (...) {
            releaseModelTextures(staged.references);
            throw;
        }
        if (tasks_ != nullptr) tasks_->submit(*staged.geometryJob);
        else staged.geometryJob->runInline();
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
            discardStagedRevision(staged);
            ++tick.revisionsFailed;
        };
        const auto diagnosticOf = [](std::exception_ptr error) -> std::string {
            try { std::rethrow_exception(error); }
            catch (const std::exception& exception) { return exception.what(); }
            catch (...) { return "Staged model revision failed without a diagnostic."; }
        };

        // The bytes of a staged arena's stream, in allocateGeometryArena's
        // upload layout.
        const auto arenaStreamBytes = [](const PreparedModelGeometry& geometry)
            -> std::span<const std::byte> {
            switch (geometry.uploadStream) {
            case GeometryArenaStream::Vertex:
                return std::as_bytes(std::span(geometry.data.vertices));
            case GeometryArenaStream::UInt16Index:
                return std::as_bytes(std::span(geometry.data.geometryArena.uint16Indices));
            case GeometryArenaStream::UInt32Index:
                return std::as_bytes(std::span(geometry.data.geometryArena.uint32Indices));
            case GeometryArenaStream::Clusters:
                return geometry.data.clusters && geometry.data.geometryArena.clusterBytes != 0
                    ? std::span<const std::byte>(geometry.data.clusters->blob)
                    : std::span<const std::byte>{};
            }
            return {};
        };

        // Background jobs go once they have run.
        std::erase_if(backgroundJobs_,
            [](const std::unique_ptr<Tasks::TaskSet>& job) { return job->isComplete(); });

        // 1. Staged revisions, oldest first. A revision whose textures and
        // geometry all went in earlier ticks swaps now, so this frame waits
        // on no upload of its own and converts no geometry. M7.9.4c: its
        // uploads are deferred, and it swaps once the backend has made them
        // visible (frames acquire them after they have completed).
        bool budgetSpent = false;
        for (size_t index = 0; index < stagedRevisions_.size();) {
            StagedRevision& staged = stagedRevisions_[index];
            if (staged.ready && !renderBackend->deferredUploadsVisible(staged.uploadTicket)) {
                ++index;
                continue;
            }
            if (staged.ready) {
                StagedRevision swapping = std::move(staged);
                stagedRevisions_.erase(stagedRevisions_.begin() +
                    static_cast<std::ptrdiff_t>(index));
                try {
                    (void)replaceResidentModel(*swapping.artifact, *swapping.product,
                        &*swapping.geometry);
                    ++tick.revisionsSwapped;
                } catch (...) {
                    fail(swapping, diagnosticOf(std::current_exception()));
                    continue;
                }
                discardStagedRevision(swapping);
                releaseCookedData(swapping);
                continue;
            }
            bool failed = false;
            while (!budgetSpent && !staged.pending.empty()) {
                const auto [viewIndex, sampler] = staged.pending.front();
                const CookedModelTextureView& view =
                    staged.product->textureViews.at(viewIndex);
                const TextureDesc desc = sharedTextureDesc(view, sampler);
                const uint64_t whole = view.payload.size();
                // M7.9.4d: a texture larger than a part goes in parts, unless
                // it has become resident meanwhile (another revision's).
                const bool inParts = staged.partial || (whole > budget.texturePartBytes &&
                    progressiveTextureTopology(desc) && !sharedTextureResident(view, sampler));
                if (!inParts) {
                    if (!withinBudget(whole)) {
                        budgetSpent = true;
                        break;
                    }
                    try {
                        staged.references.push_back(acquireSharedTexture(view, sampler, false,
                            &staged.uploadTicket).texture);
                    } catch (...) {
                        fail(staged, diagnosticOf(std::current_exception()));
                        failed = true;
                        break;
                    }
                    staged.pending.erase(staged.pending.begin());
                    tick.uploadedBytes += whole;
                    tick.stagedBytes += whole;
                    ++tick.stagedTextures;
                    ++uploads;
                    continue;
                }
                // The first part: the coarse levels up to a part; then one
                // finer level per part (payload in upload order, finest first).
                uint32_t level = 0;
                uint32_t levelCount = 1;
                if (!staged.partial) {
                    level = 1;
                    while (level + 1 < desc.mipLevels && textureLevelRangeDataSize(desc, level,
                            desc.mipLevels - level) > budget.texturePartBytes)
                        ++level;
                    levelCount = desc.mipLevels - level;
                } else {
                    level = staged.partial->firstUploadedLevel - 1;
                }
                const uint64_t offset = textureLevelRangeDataSize(desc, 0, level);
                const uint64_t size = textureLevelRangeDataSize(desc, level, levelCount);
                if (!withinBudget(size)) {
                    budgetSpent = true;
                    break;
                }
                const std::span<const std::byte> bytes = std::span(view.payload).subspan(
                    static_cast<size_t>(offset), static_cast<size_t>(size));
                try {
                    renderBackend->beginDeferredUploads();
                    try {
                        if (!staged.partial) {
                            const TextureHandle texture =
                                renderBackend->allocateTextureLevels(desc, level, bytes);
                            staged.partial.emplace(StagedRevision::PartialTexture{
                                .texture = texture, .desc = desc,
                                .firstUploadedLevel = level });
                        } else {
                            renderBackend->uploadTextureLevels(staged.partial->texture,
                                level, bytes);
                            staged.partial->firstUploadedLevel = level;
                        }
                    } catch (...) {
                        (void)renderBackend->endDeferredUploads();
                        throw;
                    }
                    const uint64_t ticket = renderBackend->endDeferredUploads();
                    staged.uploadTicket = (std::max)(staged.uploadTicket, ticket);
                    if (staged.partial->firstUploadedLevel == 0) {
                        // Complete: a shared texture now (or the resident one,
                        // should another have registered it meanwhile).
                        const TextureHandle texture = std::exchange(staged.partial, {})->texture;
                        if (sharedTextureResident(view, sampler)) {
                            renderBackend->freeTexture(texture);
                            staged.references.push_back(acquireSharedTexture(view, sampler,
                                false, &staged.uploadTicket).texture);
                        } else {
                            staged.references.push_back(
                                registerSharedTexture(view, sampler, texture, ticket).texture);
                        }
                        staged.pending.erase(staged.pending.begin());
                        ++tick.stagedTextures;
                    }
                } catch (...) {
                    fail(staged, diagnosticOf(std::current_exception()));
                    failed = true;
                    break;
                }
                tick.uploadedBytes += size;
                tick.stagedBytes += size;
                ++tick.stagedTextureParts;
                ++uploads;
            }
            // The geometry follows the textures, once converted: the LOD
            // residency floor, the arena reserved, then its bytes in parts.
            // Unchanged geometry (M7.9.4b) uploads nothing and is ready.
            if (!failed && (!budgetSpent || staged.reuseGeometry) && staged.pending.empty() &&
                !staged.geometry && staged.geometryJob->isComplete()) {
                StagedGeometryJob& job = *staged.geometryJob;
                try {
                    if (job.wasCancelled() || !job.result.valid()) {
                        throw std::runtime_error(job.diagnostic.empty()
                            ? "Staged model geometry conversion did not run."
                            : job.diagnostic);
                    }
                    RuntimeModelCpuData& data = *job.result.data;
                    const RuntimeModelLodResidencyStats lodResidency =
                        applyRuntimeModelLodResidencyFloor(data, minimumResidentLodLevel_);
                    if (staged.reuseGeometry) {
                        staged.geometry.emplace(PreparedModelGeometry{
                            .data = std::move(data),
                            .lodResidency = lodResidency,
                            .uploaded = true,
                        });
                        ++tick.reusedGeometries;
                    } else {
                        GeometryArenaAllocation arena = reserveModelArena(data);
                        staged.geometry.emplace(PreparedModelGeometry{
                            .data = std::move(data),
                            .lodResidency = lodResidency,
                            .arena = std::move(arena),
                        });
                    }
                } catch (...) {
                    fail(staged, diagnosticOf(std::current_exception()));
                    failed = true;
                }
            }
            while (!failed && !budgetSpent && staged.geometry && !staged.geometry->uploaded) {
                PreparedModelGeometry& geometry = *staged.geometry;
                const std::span<const std::byte> stream = arenaStreamBytes(geometry);
                if (geometry.uploadOffset == stream.size()) {
                    if (geometry.uploadStream == kLastGeometryArenaStream) {
                        geometry.uploaded = true;
                        ++tick.stagedGeometries;
                    } else {
                        geometry.uploadStream = static_cast<GeometryArenaStream>(
                            static_cast<uint32_t>(geometry.uploadStream) + 1u);
                        geometry.uploadOffset = 0;
                    }
                    continue;
                }
                const uint64_t size = std::min<uint64_t>(
                    std::max<uint64_t>(budget.geometryPartBytes, 1u),
                    stream.size() - geometry.uploadOffset);
                if (!withinBudget(size)) {
                    budgetSpent = true;
                    break;
                }
                try {
                    renderBackend->beginDeferredUploads();
                    try {
                        renderBackend->uploadGeometryArenaBytes(
                            geometry.arena.primitiveGeometry, geometry.uploadStream,
                            geometry.uploadOffset,
                            stream.subspan(static_cast<size_t>(geometry.uploadOffset),
                                static_cast<size_t>(size)));
                    } catch (...) {
                        (void)renderBackend->endDeferredUploads();
                        throw;
                    }
                    staged.uploadTicket = (std::max)(staged.uploadTicket,
                        renderBackend->endDeferredUploads());
                } catch (...) {
                    fail(staged, diagnosticOf(std::current_exception()));
                    failed = true;
                    break;
                }
                geometry.uploadOffset += size;
                tick.uploadedBytes += size;
                tick.stagedBytes += size;
                ++tick.stagedGeometryParts;
                ++uploads;
            }
            if (failed) {
                stagedRevisions_.erase(stagedRevisions_.begin() +
                    static_cast<std::ptrdiff_t>(index));
                continue;
            }
            staged.ready = staged.pending.empty() && staged.geometry &&
                staged.geometry->uploaded;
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
