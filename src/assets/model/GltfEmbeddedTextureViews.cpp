// glTF embedded texture views: per-view texture cooks, their DDC reuse and
// (M7.9.1c) child artifacts. Split from GltfModelImporter.cpp in M7.9.1c.3.
#include "assets/model/GltfImporterInternal.h"

#include "assets/cooker/CookJobs.h"
#include "assets/cooker/CookKey.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "assets/model/ModelProduct.h"
#include "assets/texture/TextureImporter.h"
#include "assets/texture/TextureProduct.h"
#include "core/tasks/TaskSystem.h"
#include "utils/Sha256.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Iridium::gltf_import {

    namespace {

        const CookSection* findSection(
            const CookProduct& product, uint32_t id) {
            const auto found = std::ranges::find_if(
                product.sections,
                [id](const CookSection& section) {
                    return section.id == id;
                });
            return found == product.sections.end()
                ? nullptr : &*found;
        }

        const CookSection* findSection(
            const CookedArtifact& artifact, uint32_t id) {
            const auto found = std::ranges::find_if(
                artifact.sections,
                [id](const CookSection& section) {
                    return section.id == id;
                });
            return found == artifact.sections.end()
                ? nullptr : &*found;
        }

        std::vector<AssetDependency> embeddedTextureDependencies() {
            return {
                {
                    .type = AssetDependencyType::Tool,
                    .location = kDirectXTexCodecId,
                    .contentHash = kDirectXTexCodecContentHash,
                },
                {
                    .type = AssetDependencyType::Tool,
                    .location = kBc7eCodecId,
                    .contentHash = kBc7eCodecContentHash,
                },
            };
        }

        std::optional<CookedModelTextureView> readEmbeddedTextureView(
            DerivedDataCache* cache,
            std::string_view cookKey,
            const AssetGuid& textureGuid,
            uint32_t sourceImageIndex,
            std::optional<CookedArtifactBlob>* cachedBlob) {
            if (!cache) return std::nullopt;
            DdcReadResult cached = cache->read(cookKey);
            if (cached.status != DdcLookupStatus::Hit ||
                !cached.blob) {
                return std::nullopt;
            }
            const CookedArtifactReadResult artifact =
                readCookedArtifact(cached.blob->bytes,
                    cached.blob->artifactHash);
            if (!artifact.valid() ||
                artifact.artifact->assetGuid != textureGuid ||
                artifact.artifact->artifactType != "iridium.texture" ||
                artifact.artifact->artifactSchemaVersion !=
                    kCookedTextureSchemaVersion ||
                artifact.artifact->cookKey != cookKey) {
                return std::nullopt;
            }
            const CookSection* manifestSection = findSection(
                *artifact.artifact, kCookedTextureManifestSection);
            const CookSection* payloadSection = findSection(
                *artifact.artifact, kCookedTexturePayloadSection);
            if (!manifestSection || !payloadSection) {
                return std::nullopt;
            }
            std::vector<CookDiagnostic> diagnostics;
            const auto manifest = readTextureManifest(
                manifestSection->bytes, diagnostics);
            if (!manifest || hasCookErrors(diagnostics) ||
                hasCookErrors(validateTextureProduct(
                    *manifest, payloadSection->bytes.size()))) {
                return std::nullopt;
            }
            CookedModelTextureView view{
                .textureGuid = textureGuid,
                .sourceImageIndex = sourceImageIndex,
                .manifest = *manifest,
                .payload = payloadSection->bytes,
            };
            view.viewKey = calculateModelTextureViewKey(view);
            if (cachedBlob) *cachedBlob = std::move(cached.blob);
            return view;
        }

        CookedArtifactBlob serializeEmbeddedTextureView(
            std::string_view cookKey,
            const AssetGuid& textureGuid,
            const CookTarget& target,
            const CookProduct& product) {
            return serializeCookedArtifact({
                .assetGuid = textureGuid,
                .artifactType = product.artifactType,
                .artifactSchemaVersion = product.artifactSchemaVersion,
                .target = target,
                .cookKey = std::string(cookKey),
                .dependencies = embeddedTextureDependencies(),
                .sections = product.sections,
            });
        }

        void storeEmbeddedTextureView(
            DerivedDataCache* cache,
            std::string_view cookKey,
            const CookedArtifactBlob& blob) {
            if (!cache) return;
            // Reuse is optional. Failure to publish an optimization must not
            // invalidate the deterministic parent model product.
            (void)cache->storeAtomic(cookKey, blob);
        }

        struct EmbeddedTextureViewResult {
            std::optional<CookedModelTextureView> view;
            // M7.9.1c: the view's texture artifact, when the cook emits
            // child artifacts.
            std::optional<CookChildArtifact> child;
            std::string error;
            bool cacheHit = false;
        };

        CookChildArtifact textureChildArtifact(std::string cookKey,
            CookedArtifactBlob blob, bool alreadyStored) {
            return CookChildArtifact{
                .cookKey = std::move(cookKey),
                .artifactHash = std::move(blob.artifactHash),
                .bytes = std::move(blob.bytes),
                .alreadyStored = alreadyStored,
            };
        }

        std::optional<EmbeddedTextureViewResult> reuseEmbeddedTextureView(
            const EmbeddedTextureViewJob& job,
            DerivedDataCache* cache,
            bool emitChild) {
            std::optional<CookedArtifactBlob> cachedBlob;
            std::optional<CookedModelTextureView> reused =
                readEmbeddedTextureView(
                    cache, job.derivedCookKey,
                    job.textureGuid,
                    job.sourceImageIndex,
                    emitChild ? &cachedBlob : nullptr);
            if (!reused) return std::nullopt;
            EmbeddedTextureViewResult result{
                .view = std::move(reused),
                .cacheHit = true,
            };
            if (emitChild) {
                result.child = textureChildArtifact(job.derivedCookKey,
                    std::move(*cachedBlob), true);
            }
            return result;
        }

        // A view's preparation in two steps: decode the image to float
        // images, then build its mip chain and payload layout. Each returns
        // the error, or nothing. M7.9.2d: the decoded images go straight to
        // the prepare; the parsed document (a serialized copy of the same
        // floats) is never built. A pre-parsed payload decodes to nothing and
        // prepares from its document. M7.9.2f: a paired-normal roughness view
        // also decodes its normal image, appended as the last image.
        std::optional<std::string> decodeEmbeddedImage(
            const ParsedSourceAsset::SubassetPayload& payload,
            const NormalizedImportSettings& settings,
            std::stop_token stopToken,
            std::vector<FloatRgbaImage>& images) {
            DecodedTextureSource decoded = decodeTextureSource({
                .relativePath = payload.suggestedPath,
                .resolvedPath = {},
                .bytes = payload.bytes,
                .stopToken = stopToken,
            }, settings);
            if (hasCookErrors(decoded.diagnostics)) {
                std::string detail;
                for (const CookDiagnostic& diagnostic : decoded.diagnostics) {
                    if (diagnostic.severity ==
                            CookDiagnosticSeverity::Error) {
                        detail = diagnostic.code + ": " +
                            diagnostic.message;
                        break;
                    }
                }
                return "Image subasset failed deterministic source decoding" +
                    (detail.empty() ? std::string(".")
                        : ": " + detail);
            }
            images = std::move(decoded.images);
            return std::nullopt;
        }

        std::optional<std::string> decodeEmbeddedTextureView(
            const EmbeddedTextureViewJob& job,
            std::stop_token stopToken,
            std::vector<FloatRgbaImage>& images) {
            if (!job.imagePayload->parsedBytes.empty()) return std::nullopt;
            if (std::optional<std::string> error = decodeEmbeddedImage(
                    *job.imagePayload, job.settings, stopToken, images)) {
                return error;
            }
            if (job.pairedNormalPayload) {
                std::vector<FloatRgbaImage> normal;
                if (std::optional<std::string> error = decodeEmbeddedImage(
                        *job.pairedNormalPayload, job.settings, stopToken, normal)) {
                    return "Paired normal image: " + *error;
                }
                images.push_back(std::move(normal.front()));
            }
            return std::nullopt;
        }

        std::optional<std::string> prepareDecodedEmbeddedTextureView(
            const EmbeddedTextureViewJob& job,
            std::stop_token stopToken,
            std::vector<FloatRgbaImage>&& images,
            PreparedTextureEncode& prepared) {
            if (!job.imagePayload->parsedBytes.empty()) {
                ParsedSourceAsset parsedTexture;
                parsedTexture.documentBytes = job.imagePayload->parsedBytes;
                prepared = prepareTextureEncode(parsedTexture, job.settings, stopToken);
            }
            else if (job.pairedNormalPayload) {
                if (images.size() < 2) {
                    return std::string("Paired normal image was not decoded.");
                }
                const FloatRgbaImage normal = std::move(images.back());
                images.pop_back();
                prepared = prepareTextureEncode(std::move(images),
                    job.settings, stopToken, &normal);
            }
            else {
                prepared = prepareTextureEncode(std::move(images),
                    job.settings, stopToken);
            }
            if (hasCookErrors(prepared.diagnostics)) {
                return std::string(
                    "Image subasset failed deterministic texture cooking.");
            }
            return std::nullopt;
        }

        EmbeddedTextureViewResult finishEmbeddedTextureView(
            const EmbeddedTextureViewJob& job,
            PreparedTextureEncode&& prepared,
            const CookTarget& target,
            DerivedDataCache* cache,
            bool emitChild) {
            const CookProduct textureProduct =
                finishTextureEncode(std::move(prepared));
            if (hasCookErrors(textureProduct.diagnostics)) {
                return {
                    .error = "Image subasset failed deterministic texture cooking.",
                };
            }
            const CookSection* manifestSection = findSection(
                textureProduct, kCookedTextureManifestSection);
            const CookSection* payloadSection = findSection(
                textureProduct, kCookedTexturePayloadSection);
            if (!manifestSection || !payloadSection) {
                return {
                    .error = "Texture importer omitted a required product section.",
                };
            }
            std::vector<CookDiagnostic> textureDiagnostics;
            const auto textureManifest = readTextureManifest(
                manifestSection->bytes, textureDiagnostics);
            if (!textureManifest ||
                hasCookErrors(textureDiagnostics)) {
                return {
                    .error = "Texture importer emitted an invalid manifest.",
                };
            }
            CookedArtifactBlob textureBlob = serializeEmbeddedTextureView(
                job.derivedCookKey, job.textureGuid, target,
                textureProduct);
            std::optional<CookChildArtifact> child;
            if (emitChild) {
                // The cooker stores children (before the parent).
                child = textureChildArtifact(job.derivedCookKey,
                    std::move(textureBlob), false);
            }
            else {
                storeEmbeddedTextureView(
                    cache, job.derivedCookKey, textureBlob);
            }
            CookedModelTextureView view{
                .textureGuid = job.textureGuid,
                .sourceImageIndex = job.sourceImageIndex,
                .manifest = *textureManifest,
                .payload = payloadSection->bytes,
            };
            view.viewKey = calculateModelTextureViewKey(view);
            return { .view = std::move(view), .child = std::move(child) };
        }

        // Peak working set of a view while it is prepared: the decoded
        // source, its float conversion and the mip chain (~1.6x the float
        // source since M7.9.2d removed the parsed-document copies). Unknown
        // extents count as a whole wave. Waves are packed to this budget; a
        // wave and the next one's preparation overlap. M7.9.2d: 2 GiB keeps
        // the first wave (prepared before any encoding starts) small; the
        // Porsche 930 peaks at about 1.9 GB of private memory.
        constexpr uint64_t kTextureViewWaveBudgetBytes = 2ull << 30;
        constexpr uint64_t kTextureViewPeakNumerator = 8;
        constexpr uint64_t kTextureViewPeakDenominator = 5;

        uint64_t estimateEmbeddedTextureViewBytes(const EmbeddedTextureViewJob& job) {
            uint64_t floatBytes = 0;
            if (!job.imagePayload->parsedBytes.empty()) {
                floatBytes = job.imagePayload->parsedBytes.size();
            }
            else if (const std::optional<TextureSourceExtent> extent =
                    probeTextureSourceExtent(job.imagePayload->suggestedPath,
                        job.imagePayload->bytes)) {
                floatBytes = static_cast<uint64_t>(extent->width) * extent->height *
                    16u * extent->images;
            }
            else {
                return kTextureViewWaveBudgetBytes;
            }
            // M7.9.2f: a paired normal adds its float image and the unit
            // normals and averages built from it (about 1.6x its floats).
            if (job.pairedNormalPayload) {
                const std::optional<TextureSourceExtent> normal =
                    probeTextureSourceExtent(job.pairedNormalPayload->suggestedPath,
                        job.pairedNormalPayload->bytes);
                if (!normal) return kTextureViewWaveBudgetBytes;
                floatBytes += static_cast<uint64_t>(normal->width) *
                    normal->height * 16u;
            }
            return floatBytes / kTextureViewPeakDenominator *
                kTextureViewPeakNumerator;
        }

        // 4x4 blocks of a full mip chain, the unit of texture progress (at
        // least one per view).
        uint64_t estimateEmbeddedTextureViewBlocks(uint64_t bytes) {
            const uint64_t floatBytes = bytes / kTextureViewPeakNumerator *
                kTextureViewPeakDenominator;
            return (std::max<uint64_t>)(1u, floatBytes / (16u * 16u) * 4u / 3u);
        }

        uint64_t encodeJobBlocks(const PreparedTextureEncode& prepared,
            const TextureEncodeJob& job) {
            const FloatRgbaImage& mip = prepared.mips[job.mip];
            const uint64_t blocksWide = (static_cast<uint64_t>(mip.width) + 3u) / 4u;
            const uint64_t blockRows = job.blockRows != 0
                ? job.blockRows
                : (static_cast<uint64_t>(mip.height) + 3u) / 4u;
            return blocksWide * blockRows;
        }

    } // namespace

    std::string embeddedTextureCookKey(
        const TextureImporter& importer,
        const AssetGuid& textureGuid,
        const ParsedSourceAsset::SubassetPayload& imagePayload,
        const NormalizedImportSettings& settings,
        const CookTarget& target) {
        const std::span<const std::byte> sourceBytes =
            !imagePayload.bytes.empty()
            ? std::span<const std::byte>(imagePayload.bytes)
            : std::span<const std::byte>(imagePayload.parsedBytes);
        return calculateCookKey({
            .assetGuid = textureGuid,
            .importerId = importer.descriptor().id,
            .importerImplementationVersion =
                importer.descriptor().implementationVersion,
            .settingsSchemaVersion = settings.schemaVersion,
            .canonicalSettings = settings.canonicalBytes,
            .sourceContentHash = sha256(sourceBytes),
            .dependencies = embeddedTextureDependencies(),
            .target = target,
            .cookerFeatureVersion =
                "gltf-embedded-texture-view-v1",
        });
    }

    // With emitChildren, `children` receives each view's texture artifact
    // in view order and the cooker (not this function) stores them.
    void cookEmbeddedTextureViews(
        CookedModelProductData& data,
        std::span<const EmbeddedTextureViewJob> jobs,
        const CookTarget& target,
        const AssetCookContext& context,
        std::stop_token stopToken,
        bool emitChildren,
        std::vector<CookChildArtifact>& children,
        std::vector<CookDiagnostic>& diagnostics) {
        if (jobs.empty()) {
            reportCookProgress(context, "textures", 0, 0,
                "No embedded texture views required");
            return;
        }
        // M7.9.2: a job graph on the Background task system (runCookJobs).
        //  0. reuse cached views and estimate the rest;
        //  then per wave of views, largest first, within a working-set
        //  budget:
        //  A. decode and prepare each view's mip chain;
        //  B. encode every strip of every mip of every view in the wave as
        //     one balanced job list;
        //  C. assemble, serialize and (without children) store each view.
        // Results are kept per view and merged in job order below, so the
        // bytes depend neither on the schedule nor on the wave budget.
        Tasks::TaskSystem* const tasks =
            Tasks::TaskSystem::forCurrentThread();
        const size_t workerCount = tasks
            ? (std::min)(jobs.size(),
                static_cast<size_t>(tasks->backgroundSlotLimit()))
            : size_t{ 1 };

        std::vector<EmbeddedTextureViewResult> results(jobs.size());
        std::vector<uint8_t> pending(jobs.size(), 0);
        std::vector<uint64_t> estimates(jobs.size(), 0);
        std::atomic_uint64_t cacheHits{ 0 };
        std::atomic_uint64_t built{ 0 };
        std::atomic_uint64_t blocksDone{ 0 };
        uint64_t blocksTotal = 0;
        const auto fail = [&](size_t index, std::string error) {
            results[index] = { .error = std::move(error) };
        };

        reportCookProgress(context, "textures", 0, 0,
            "Reusing cached texture views");
        runCookJobs(jobs.size(), [&](size_t index) {
            try {
                if (stopToken.stop_requested()) return;
                if (std::optional<EmbeddedTextureViewResult> reused =
                        reuseEmbeddedTextureView(jobs[index],
                            context.derivedDataCache, emitChildren)) {
                    results[index] = std::move(*reused);
                    cacheHits.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                pending[index] = 1;
                estimates[index] = estimateEmbeddedTextureViewBytes(jobs[index]);
            }
            catch (const std::exception& exception) {
                fail(index, exception.what());
            }
        }, "asset.gltf.texture_views.reuse");
        if (stopToken.stop_requested()) {
            throw std::runtime_error(
                "glTF embedded texture cooking was cancelled.");
        }

        // A reused view counts as one completed unit.
        blocksTotal = cacheHits.load();
        blocksDone.store(blocksTotal);
        std::vector<size_t> order;
        for (size_t index = 0; index < jobs.size(); ++index) {
            if (!pending[index]) continue;
            order.push_back(index);
            blocksTotal += estimateEmbeddedTextureViewBlocks(estimates[index]);
        }
        std::ranges::stable_sort(order, std::greater<>{},
            [&](size_t index) { return estimates[index]; });
        std::vector<std::vector<size_t>> waves;
        uint64_t waveBytes = 0;
        for (const size_t index : order) {
            if (waves.empty() || (waveBytes + estimates[index] >
                    kTextureViewWaveBudgetBytes && !waves.back().empty())) {
                waves.emplace_back();
                waveBytes = 0;
            }
            waves.back().push_back(index);
            waveBytes += estimates[index];
        }
        const auto reportBlocks = [&](uint64_t done, std::string detail) {
            reportCookProgress(context, "textures",
                (std::min)(done, blocksTotal), blocksTotal, std::move(detail));
        };
        reportBlocks(blocksDone.load(), "Cooking " + std::to_string(order.size()) +
            " texture views (" + std::to_string(cacheHits.load()) +
            " cached) on " + std::to_string(workerCount) + " workers in " +
            std::to_string(waves.size()) + " waves");

        // M7.9.2b: the next wave's prepare jobs share one job list with the
        // current wave's strips (prepares first, so they start at once), so
        // decoding overlaps encoding instead of idling the workers between
        // waves. At most two waves are in memory.
        struct WaveState {
            std::vector<PreparedTextureEncode> prepared;
            std::vector<uint8_t> ready;
        };
        struct StripJob {
            size_t slot = 0;
            TextureEncodeJob job;
        };
        const auto makeWave = [&](size_t waveIndex) {
            return WaveState{
                .prepared = std::vector<PreparedTextureEncode>(waves[waveIndex].size()),
                .ready = std::vector<uint8_t>(waves[waveIndex].size(), 0),
            };
        };
        // Returns whether the view decoded; a failure is recorded.
        const auto decodeSlot = [&](size_t waveIndex, size_t slot,
                std::vector<FloatRgbaImage>& images) {
            const size_t index = waves[waveIndex][slot];
            try {
                if (stopToken.stop_requested()) return false;
                if (std::optional<std::string> error = decodeEmbeddedTextureView(
                        jobs[index], stopToken, images)) {
                    fail(index, std::move(*error));
                    return false;
                }
                return true;
            }
            catch (const std::exception& exception) {
                fail(index, exception.what());
                return false;
            }
        };
        const auto prepareDecodedSlot = [&](WaveState& state, size_t waveIndex,
                size_t slot, std::vector<FloatRgbaImage>&& images) {
            const size_t index = waves[waveIndex][slot];
            try {
                if (stopToken.stop_requested()) return;
                if (std::optional<std::string> error =
                        prepareDecodedEmbeddedTextureView(jobs[index], stopToken,
                            std::move(images), state.prepared[slot])) {
                    fail(index, std::move(*error));
                    return;
                }
                state.ready[slot] = 1;
            }
            catch (const std::exception& exception) {
                fail(index, exception.what());
            }
        };
        const auto prepareSlot = [&](WaveState& state, size_t waveIndex, size_t slot) {
            std::vector<FloatRgbaImage> images;
            if (decodeSlot(waveIndex, slot, images)) {
                prepareDecodedSlot(state, waveIndex, slot, std::move(images));
            }
        };

        // M7.9.2d: nothing else runs while the first wave prepares. Its views
        // decode in parallel (the decoders are single-threaded) and then
        // prepare one at a time, largest first, so each view's row bands get
        // every worker. Preparing them side by side would admit each view's
        // band sets under that view's one slot, leaving the largest view's
        // mips serial on the critical path.
        WaveState current = waves.empty() ? WaveState{} : makeWave(0);
        if (!waves.empty()) {
            std::vector<std::vector<FloatRgbaImage>> decoded(waves[0].size());
            std::vector<uint8_t> decodedOk(waves[0].size(), 0);
            runCookJobs(waves[0].size(), [&](size_t slot) {
                decodedOk[slot] = decodeSlot(0, slot, decoded[slot]) ? 1 : 0;
            }, "asset.gltf.texture_views.decode");
            for (size_t slot = 0; slot < waves[0].size(); ++slot) {
                if (!decodedOk[slot]) continue;
                prepareDecodedSlot(current, 0, slot, std::move(decoded[slot]));
                decoded[slot] = {};
            }
        }
        for (size_t waveIndex = 0; waveIndex < waves.size() &&
                !stopToken.stop_requested(); ++waveIndex) {
            const std::vector<size_t>& wave = waves[waveIndex];
            const std::string waveLabel = "wave " + std::to_string(waveIndex + 1) +
                "/" + std::to_string(waves.size());
            std::vector<StripJob> strips;
            for (size_t slot = 0; slot < wave.size(); ++slot) {
                if (!current.ready[slot]) continue;
                for (const TextureEncodeJob& job :
                        textureEncodeJobs(current.prepared[slot], tasks != nullptr)) {
                    strips.push_back({ slot, job });
                }
            }
            const bool hasNext = waveIndex + 1 < waves.size();
            WaveState next = hasNext ? makeWave(waveIndex + 1) : WaveState{};
            const size_t prepares = hasNext ? waves[waveIndex + 1].size() : 0;
            reportBlocks(blocksDone.load(), "Encoding " +
                std::to_string(strips.size()) + " jobs of " +
                std::to_string(wave.size()) + " texture views (" + waveLabel + ")");
            std::vector<std::exception_ptr> stripErrors(strips.size());
            runCookJobs(prepares + strips.size(), [&](size_t item) {
                if (item < prepares) {
                    prepareSlot(next, waveIndex + 1, item);
                    return;
                }
                const size_t stripIndex = item - prepares;
                const StripJob& strip = strips[stripIndex];
                try {
                    if (stopToken.stop_requested()) {
                        throw std::runtime_error("Texture cook was cancelled.");
                    }
                    runTextureEncodeJob(current.prepared[strip.slot], strip.job);
                    const uint64_t blocks =
                        encodeJobBlocks(current.prepared[strip.slot], strip.job);
                    reportBlocks(blocksDone.fetch_add(blocks,
                            std::memory_order_relaxed) + blocks,
                        "Encoding " + jobs[wave[strip.slot]].imageKey +
                            " (" + waveLabel + ")");
                }
                catch (...) {
                    stripErrors[stripIndex] = std::current_exception();
                }
            }, "asset.gltf.texture_views.encode");
            if (stopToken.stop_requested()) break;
            // The first failing job of a view, in job order, is its error.
            for (size_t item = 0; item < strips.size(); ++item) {
                if (!stripErrors[item] || !current.ready[strips[item].slot]) continue;
                current.ready[strips[item].slot] = 0;
                try {
                    std::rethrow_exception(stripErrors[item]);
                }
                catch (const std::exception& exception) {
                    fail(wave[strips[item].slot], exception.what());
                }
            }

            runCookJobs(wave.size(), [&](size_t slot) {
                const size_t index = wave[slot];
                if (!current.ready[slot]) return;
                try {
                    results[index] = finishEmbeddedTextureView(jobs[index],
                        std::move(current.prepared[slot]), target,
                        context.derivedDataCache, emitChildren);
                    if (results[index].view) {
                        built.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                catch (const std::exception& exception) {
                    fail(index, exception.what());
                }
            }, "asset.gltf.texture_views.finish");
            reportBlocks(blocksDone.load(), "Cooked " +
                std::to_string(built.load()) + " of " +
                std::to_string(order.size()) + " texture views (" + waveLabel + ")");
            current = std::move(next);
        }

        if (stopToken.stop_requested()) {
            throw std::runtime_error(
                "glTF embedded texture cooking was cancelled.");
        }
        if (emitChildren) {
            // One job per view (views are deduplicated by recipe).
            children.resize(data.textureViews.size());
        }
        for (size_t index = 0; index < jobs.size(); ++index) {
            const EmbeddedTextureViewJob& job = jobs[index];
            EmbeddedTextureViewResult& result = results[index];
            if (!result.view) {
                addError(diagnostics, "GLTF_TEXTURE_COOK",
                    job.imageKey,
                    result.error.empty()
                        ? "Image subasset texture view did not complete."
                        : std::move(result.error));
                continue;
            }
            data.textureViews[job.outputIndex] =
                std::move(*result.view);
            if (emitChildren) {
                children[job.outputIndex] = std::move(*result.child);
            }
        }
        // M7.9.2f: distinct recipes can cook to the same view (a roughness
        // map that is zero everywhere bakes every factor to zero, for one).
        // A view's identity is its key, so keep the first and point the
        // bindings of the others at it.
        if (!hasCookErrors(diagnostics)) {
            std::map<std::string, uint32_t> firstByKey;
            std::vector<uint32_t> remap(data.textureViews.size());
            std::vector<CookedModelTextureView> unique;
            std::vector<CookChildArtifact> uniqueChildren;
            for (size_t index = 0; index < data.textureViews.size(); ++index) {
                const auto [found, inserted] = firstByKey.emplace(
                    data.textureViews[index].viewKey,
                    static_cast<uint32_t>(unique.size()));
                remap[index] = found->second;
                if (!inserted) continue;
                unique.push_back(std::move(data.textureViews[index]));
                if (emitChildren) uniqueChildren.push_back(std::move(children[index]));
            }
            if (unique.size() != data.textureViews.size()) {
                for (CookedModelMaterial& material : data.materials) {
                    for (CookedModelTextureBinding& binding : material.textureBindings) {
                        binding.textureViewIndex = remap[binding.textureViewIndex];
                    }
                }
            }
            data.textureViews = std::move(unique);
            if (emitChildren) children = std::move(uniqueChildren);
        }
        reportCookProgress(context, "textures", blocksTotal, blocksTotal,
            "Embedded texture views complete (" +
                std::to_string(built.load()) + " built, " +
                std::to_string(cacheHits.load()) + " cache hits)");
    }

} // namespace Iridium::gltf_import
