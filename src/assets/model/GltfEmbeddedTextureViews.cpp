// glTF embedded texture views: per-view texture cooks, their DDC reuse and
// (M7.9.1c) child artifacts. Split from GltfModelImporter.cpp in M7.9.1c.3.
#include "assets/model/GltfImporterInternal.h"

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
            return {{
                .type = AssetDependencyType::Tool,
                .location = kDirectXTexCodecId,
                .contentHash = kDirectXTexCodecContentHash,
            }};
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

        EmbeddedTextureViewResult cookEmbeddedTextureView(
            const EmbeddedTextureViewJob& job,
            const CookTarget& target,
            DerivedDataCache* cache,
            bool emitChild,
            std::stop_token stopToken) {
            try {
                if (stopToken.stop_requested()) {
                    return { .error = "Texture view cook was cancelled." };
                }
                std::optional<CookedArtifactBlob> cachedBlob;
                if (std::optional<CookedModelTextureView> reused =
                        readEmbeddedTextureView(
                            cache, job.derivedCookKey,
                            job.textureGuid,
                            job.sourceImageIndex,
                            emitChild ? &cachedBlob : nullptr)) {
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

                TextureImporter textureImporter;
                ParsedSourceAsset parsedTexture;
                if (!job.imagePayload->parsedBytes.empty()) {
                    parsedTexture.documentBytes =
                        job.imagePayload->parsedBytes;
                }
                else {
                    parsedTexture = textureImporter.parse({
                        .relativePath = job.imagePayload->suggestedPath,
                        .resolvedPath = {},
                        .bytes = job.imagePayload->bytes,
                        .stopToken = stopToken,
                    }, job.settings);
                    if (hasCookErrors(parsedTexture.diagnostics)) {
                        std::string detail;
                        for (const CookDiagnostic& diagnostic :
                                parsedTexture.diagnostics) {
                            if (diagnostic.severity ==
                                    CookDiagnosticSeverity::Error) {
                                detail = diagnostic.code + ": " +
                                    diagnostic.message;
                                break;
                            }
                        }
                        return {
                            .error = "Image subasset failed deterministic source decoding" +
                                (detail.empty() ? std::string(".")
                                    : ": " + detail),
                        };
                    }
                }

                const CookProduct textureProduct = textureImporter.cook(
                    parsedTexture, job.settings, target, {
                        .assetGuid = job.textureGuid,
                    }, stopToken);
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
            catch (const std::exception& exception) {
                return { .error = exception.what() };
            }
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
        // M7R R5b.2 (ADR-0015): a Background parallelFor on the engine
        // task system replaces the fork-join of up to 16 threads. A cook
        // task waiting here admits it under its own admission slot;
        // without a task system on this thread the views cook serially.
        // Results are merged in job order below, so bytes do not depend
        // on the schedule.
        Tasks::TaskSystem* const tasks =
            Tasks::TaskSystem::forCurrentThread();
        const size_t workerCount = tasks
            ? (std::min)(jobs.size(),
                static_cast<size_t>(tasks->backgroundSlotLimit()))
            : size_t{ 1 };
        reportCookProgress(context, "textures", 0, jobs.size(),
            "Cooking unique embedded texture views on " +
                std::to_string(workerCount) + " workers");

        std::vector<EmbeddedTextureViewResult> results(jobs.size());
        std::atomic_uint64_t completed{ 0 };
        std::atomic_uint64_t cacheHits{ 0 };
        std::atomic_uint64_t built{ 0 };
        const auto cookJob = [&](size_t jobIndex) {
            results[jobIndex] = cookEmbeddedTextureView(
                jobs[jobIndex], target,
                context.derivedDataCache,
                emitChildren,
                stopToken);
            const bool hit = results[jobIndex].cacheHit;
            if (hit) {
                cacheHits.fetch_add(1,
                    std::memory_order_relaxed);
            }
            else if (results[jobIndex].view) {
                built.fetch_add(1,
                    std::memory_order_relaxed);
            }
            const uint64_t count = completed.fetch_add(
                1, std::memory_order_relaxed) + 1;
            const char* outcome = hit
                ? "cache hit: "
                : results[jobIndex].view
                    ? "cooked: " : "failed: ";
            reportCookProgress(context, "textures",
                count, jobs.size(),
                std::string(outcome) +
                    jobs[jobIndex].imageKey);
        };
        if (tasks != nullptr) {
            tasks->parallelFor(Tasks::TaskPriority::Background,
                static_cast<uint32_t>(jobs.size()), 1,
                [&](Tasks::TaskRange range, uint32_t) {
                    for (uint32_t jobIndex = range.begin;
                        jobIndex < range.end &&
                            !stopToken.stop_requested();
                        ++jobIndex) {
                        cookJob(jobIndex);
                    }
                }, "asset.gltf.texture_views");
        }
        else {
            for (size_t jobIndex = 0; jobIndex < jobs.size() &&
                !stopToken.stop_requested(); ++jobIndex) {
                cookJob(jobIndex);
            }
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
        reportCookProgress(context, "textures", jobs.size(), jobs.size(),
            "Embedded texture views complete (" +
                std::to_string(built.load()) + " built, " +
                std::to_string(cacheHits.load()) + " cache hits)");
    }

} // namespace Iridium::gltf_import
