#pragma once

#include <unordered_map>
#include <string>
#include <string_view>
#include <memory>
#include <functional>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <algorithm>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>
#include "renderer/rhi/Mesh.h"
#include "renderer/rhi/IRenderBackend.h"
#include "renderer/rhi/EditorRenderBridge.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/CookedArtifactResolver.h"
#include "assets/environment/EnvironmentProduct.h"
#include "assets/model/ModelRuntimeProduct.h"
#include "assets/model/ClusterPageStreamer.h"
#include "assets/model/MaterialPreviewCompileQueue.h"
#include "assets/MaterialProvenance.h"
#include "material/MaterialTextureCompatibility.h"

namespace Iridium {

    struct LoadedEnvironmentAsset {
        EnvironmentLightingHandles lighting;
        AssetGuid assetGuid;
        std::string cookKey;
        CookedEnvironmentManifest manifest;
        // The small shared split-sum product is retained so an explicit
        // scene-probe bake can emit a complete versioned environment artifact
        // without reading a renderer-owned texture back from the GPU.
        std::vector<std::byte> brdfLut;
    };

    struct CookedMaterialRuntimeBinding {
        AssetGuid materialGuid;
        CompiledTransparencyPolicy transparency;
        TransparencyExecutionMode transparencyExecutionMode =
            TransparencyExecutionMode::Classified;
        MaterialBinding binding;
    };

    // M7.9.3c/d: per-tick limits shared by staged revision textures and
    // progressive texture levels. At least one upload goes per tick, so an
    // item larger than the byte budget still makes progress.
    struct TextureStreamingBudget {
        uint64_t bytes = 64ull << 20;
        double cpuMilliseconds = 1.0;
        // M7.9.3e: a staged geometry arena uploads in parts of at most this
        // many bytes, each part one upload under the budget.
        uint64_t geometryPartBytes = 4ull << 20;
        // M7.9.4d: a staged texture larger than this uploads in parts: its
        // coarse levels up to this size first, then one finer level per
        // part (a level larger than this is one part).
        uint64_t texturePartBytes = 4ull << 20;
    };

    struct TextureStreamingTick {
        // Every texture upload of the tick, staged and progressive.
        uint64_t uploadedBytes = 0;
        // Progressive levels (M7.9.3c).
        uint32_t levelsUploaded = 0;
        uint32_t texturesCompleted = 0;
        uint32_t failed = 0;
        uint32_t pendingTextures = 0;
        uint64_t pendingBytes = 0;
        // Staged revisions (M7.9.3d): stagedBytes counts their textures and
        // geometry arenas (M7.9.3d.2). stagedGeometries counts arenas whose
        // last part went this tick; stagedGeometryParts every part (M7.9.3e).
        uint64_t stagedBytes = 0;
        // Textures whose last part went this tick; stagedTextureParts counts
        // the parts of textures uploaded in parts (M7.9.4d).
        uint32_t stagedTextures = 0;
        uint32_t stagedTextureParts = 0;
        uint32_t stagedGeometries = 0;
        uint32_t stagedGeometryParts = 0;
        // Revisions that keep the resident arena (M7.9.4b): converted
        // this tick, nothing uploaded.
        uint32_t reusedGeometries = 0;
        // Swapped in, or published for the first time (M7.9.3e).
        uint32_t revisionsSwapped = 0;
        uint32_t revisionsFailed = 0;
        uint32_t pendingRevisions = 0;
        double cpuMilliseconds = 0.0;
    };

    // M7.9.3d/e: the bytes a model publication uploads, by part. A staged
    // publication (stageSelfContainedModelRevision) uploads its geometry in
    // parts and its new textures whole, each within the streaming budget,
    // then publishes in one tick: materials, plus a first publication's
    // texture tails when progressive. A synchronous load uploads everything
    // at once.
    struct ModelUploadEstimate {
        uint64_t geometryBytes = 0;
        uint64_t materialBytes = 0;
        uint64_t textureBytes = 0;
        uint64_t textureTailBytes = 0;
        uint64_t largestTextureBytes = 0;

        // The largest single-frame upload of a staged publication: its
        // publishing tick or one whole texture.
        [[nodiscard]] uint64_t stagedAtomicBytes(bool firstPublication,
            bool progressive) const noexcept {
            const uint64_t publication = materialBytes +
                (firstPublication && progressive ? textureTailBytes : 0u);
            return publication > largestTextureBytes ? publication : largestTextureBytes;
        }
    };
    [[nodiscard]] ModelUploadEstimate estimateModelUpload(
        const CookedModelProductData& product, uint32_t tailMaxDimension = 128);

    struct StagedRevisionFailure {
        AssetGuid assetGuid;
        std::string cookKey;
        std::string diagnostic;
    };

    class AssetManager {
    public:
        explicit AssetManager(IRenderBackend* renderBackend,
            TransparencyExecutionMode runtimeTransparencyExecutionMode =
                TransparencyExecutionMode::Classified,
            uint32_t minimumResidentLodLevel = 0);
        ~AssetManager();

        // M8.3: load the cluster DAGs of schema 10 models and upload them with
        // the model's geometry (the virtualized geometry path). Off by
        // default; set before any model is loaded.
        // M8b.4: pageBudgetBytes is the size of the cluster page pool; with
        // it, models load only their cluster indices and root pages and the
        // rest is streamed. 0 keeps every page resident.
        void setClusterGeometryEnabled(bool enabled, uint64_t pageBudgetBytes = 0);
        // Once per frame: page requests in, loads, installs and evictions.
        // Uploads at most `uploadBudgetBytes` (one page always goes) and
        // returns the bytes uploaded.
        uint64_t streamClusterPages(uint64_t uploadBudgetBytes);
        [[nodiscard]] const ClusterPageStreamer::Statistics&
            clusterPageStatistics() const noexcept {
            return clusterPages_.statistics();
        }

        // M7.9.3c progressive texture publication. When enabled, a model's
        // first publication uploads each texture's mip tail (levels no larger
        // than tailMaxDimension) with the model and leaves finer levels to
        // streamTextures, coarse to fine across textures. A replacement of a
        // resident model never streams its own new textures: a parent
        // revision is never shown with streaming children. Off by default:
        // tools without a streaming tick load in full.
        void setProgressiveTexturePublication(bool enabled,
            uint32_t tailMaxDimension = 128) noexcept {
            progressiveTextures_ = enabled;
            progressiveTailMaxDimension_ = tailMaxDimension;
        }
        [[nodiscard]] bool progressiveTexturePublication() const noexcept {
            return progressiveTextures_;
        }
        [[nodiscard]] uint32_t progressiveTailMaxDimension() const noexcept {
            return progressiveTailMaxDimension_;
        }
        // M7.9.3d staged revisions. A new revision of a resident model keeps
        // the resident revision on screen while its new textures upload in
        // full, within streamTextures' budget, and (M7.9.3d.2) its geometry
        // converts on a worker, then uploads in a tick of its own; the tick
        // after the last upload, the model swaps to the new revision in one
        // step (materials upload then). Textures the revisions share are
        // reused.
        // - A model that is not resident stages too (M7.9.3e): its geometry
        //   converts and uploads, and (full load) its textures, then it is
        //   published in one tick, with its texture tails when progressive.
        //   findCookedModel finds it from then on.
        // - A revision equal to the resident one cancels any staging.
        // - A newer revision replaces a staging one of the same model.
        // Returns the resident model, whose contents are the resident
        // revision until the swap, or null for a first publication. Failures
        // are reported by takeStagedRevisionFailures.
        std::shared_ptr<ModelAsset> stageSelfContainedModelRevision(
            std::shared_ptr<const CookedArtifact> artifact,
            std::shared_ptr<const CookedModelProductData> product);
        [[nodiscard]] size_t pendingStagedRevisions() const noexcept {
            return stagedRevisions_.size();
        }
        [[nodiscard]] bool isRevisionStaged(AssetGuid assetGuid,
            std::string_view cookKey) const noexcept {
            return std::ranges::any_of(stagedRevisions_, [&](const StagedRevision& staged) {
                return staged.assetGuid == assetGuid && staged.artifact->cookKey == cookKey;
            });
        }
        [[nodiscard]] std::vector<StagedRevisionFailure> takeStagedRevisionFailures() {
            return std::exchange(stagedRevisionFailures_, {});
        }
        // One tick: staged revisions first (swaps, then new textures), then
        // progressive levels, under one budget.
        TextureStreamingTick streamTextures(const TextureStreamingBudget& budget);
        [[nodiscard]] size_t pendingTextureStreams() const noexcept {
            return textureStreams_.size();
        }

        // Editor texture ids (material previews and thumbnails) come from the
        // editor bridge (M7R R3c.10); null without one, e.g. in tools.
        void setEditorRenderBridge(IEditorRenderBridge* bridge) noexcept {
            editorBridge_ = bridge;
        }
        // Material-preview compiles run as Normal tasks on it (M7R R5b.2); null
        // compiles them inline.
        void setTaskSystem(Tasks::TaskSystem* tasks) {
            previewCompiler_.setTaskSystem(tasks);
            tasks_ = tasks;
            clusterPages_.setTaskSystem(tasks);
        }

        // M7.9.1c: `children` resolves the texture children of a schema 8
        // parent; the *File variants use the DDC that holds the file.
        std::shared_ptr<ModelAsset> loadModelFromCookedArtifact(
            const CookedArtifact& artifact,
            std::span<const RuntimeMaterialBinding> materials,
            const CookedArtifactResolver* children = nullptr);
        std::shared_ptr<ModelAsset>
            loadCompleteModelFromCookedArtifact(
                const CookedArtifact& artifact,
                std::span<const RuntimeTextureViewBinding>
                    textureViews,
                const RuntimeMaterialFallbacks& fallbacks,
                const CookedArtifactResolver* children = nullptr);
        std::shared_ptr<ModelAsset>
            loadSelfContainedModelFromCookedArtifact(
                const CookedArtifact& artifact,
                const CookedArtifactResolver* children = nullptr);
        std::shared_ptr<ModelAsset>
            loadSelfContainedModelFromCookedArtifactFile(
                const std::filesystem::path& path);
        [[nodiscard]] std::shared_ptr<ModelAsset>
            loadBuiltInCubeModel();
        std::shared_ptr<ModelAsset>
            replaceSelfContainedModelFromCookedArtifact(
                const CookedArtifact& artifact,
                const CookedArtifactResolver* children = nullptr);
        std::shared_ptr<ModelAsset>
            replaceSelfContainedModelFromCookedProduct(
                const CookedArtifact& artifact,
                const CookedModelProductData& product);
        std::shared_ptr<ModelAsset>
            replaceSelfContainedModelFromCookedArtifactFile(
                const std::filesystem::path& path);
        [[nodiscard]] LoadedEnvironmentAsset
            loadEnvironmentFromCookedArtifact(
                const CookedArtifact& artifact);
        [[nodiscard]] LoadedEnvironmentAsset
            loadEnvironmentFromCookedArtifactFile(
                const std::filesystem::path& path);
        void releaseEnvironment(EnvironmentLightingHandles lighting);
        [[nodiscard]] std::shared_ptr<ModelAsset>
            findCookedModel(AssetGuid assetGuid) const;
        // Preview requests are consumed before beginFrame, never while UI command
        // buffers are being recorded. Shared imported materials remain immutable.
        void requestMaterialPreview(AssetGuid document, AssetGuid root,
            const std::map<AssetGuid, SourceMaterial>& sources,
            const nlohmann::json& settings, std::string_view sourceCookKey,
            const nlohmann::json& publishedSettings);
        void processMaterialPreviews(std::span<const AssetGuid> openDocuments);
        [[nodiscard]] std::shared_ptr<ModelAsset> findMaterialPreview(AssetGuid document) const;
        [[nodiscard]] std::string materialPreviewDiagnostic(AssetGuid document) const;
        [[nodiscard]] std::optional<MaterialBinding>
            findCookedMaterial(
                AssetGuid materialGuid) const;
        [[nodiscard]] std::optional<CookedMaterialRuntimeBinding>
            findCookedMaterialRuntime(
                AssetGuid materialGuid) const;

        // Instead of returning a Vulkan-tied 'Texture' struct, we return the lightweight ticket.
        [[nodiscard]] std::span<const MaterialProvenance> getMaterialProvenance(
            const ModelAsset& model) const;
        [[nodiscard]] void* getMaterialTexturePreview(TextureHandle texture) const;
        [[nodiscard]] std::optional<AssetGuid>
            publishEditorThumbnail(
                AssetGuid assetGuid,
                uint32_t width,
                uint32_t height,
                std::span<const std::byte> rgba8);
        void publishEditorDetailThumbnail(
            AssetGuid assetGuid,
            uint32_t width,
            uint32_t height,
            std::span<const std::byte> rgba8);
        [[nodiscard]] void* getEditorThumbnail(
            AssetGuid assetGuid);
        [[nodiscard]] void*
            getEditorDetailThumbnail(
                AssetGuid assetGuid);

        std::function<void(std::shared_ptr<ModelAsset>)> onModelLoadedCallback;

    private:
        IRenderBackend* renderBackend;
        IEditorRenderBridge* editorBridge_ = nullptr;
        struct PreviewInputs {
            CookedModelProductData product; // Material/primitive metadata only; no geometry copies.
            std::vector<RuntimeTextureViewBinding> views;
            RuntimeMaterialFallbacks fallbacks;
            std::string cookKey;
        };
        struct MaterialPreview {
            AssetGuid root;
            std::map<AssetGuid, SourceMaterial> sources;
            nlohmann::json settings;
            nlohmann::json publishedSettings;
            std::string sourceCookKey;
            std::string cookKey;
            std::string diagnostic;
            bool pending = true;
            uint64_t requestSerial = 0;
            std::map<AssetGuid, CompiledTransparencyPolicy> preparedPrimitivePolicies;
            std::map<AssetGuid, CompiledTransparencyPolicy> publishedPrimitivePolicies;
            std::shared_ptr<ModelAsset> model;
            std::vector<MaterialBinding> ownedBindings;
            std::vector<CanonicalMaterialAsset> canonicalAssets;
        };
        std::map<AssetGuid, PreviewInputs> previewInputs_;
        // M7.9.3b: cooked-model textures by content (texture view key, which
        // hashes the texture GUID, manifest and payload) and sampler, shared by
        // every loaded revision that binds them. A revision that keeps a view
        // reuses it instead of uploading it again; the last release frees it.
        // M7.9.4c: deferredTicket is the backend ticket of a texture a staged
        // revision uploaded with deferred visibility (0 once visible or when
        // uploaded otherwise).
        struct SharedTexture {
            std::string viewKey;
            SamplerDesc sampler;
            MaterialTextureBinding binding;
            uint32_t references = 0;
            uint64_t deferredTicket = 0;
        };
        std::map<TextureHandle, SharedTexture> sharedTextures_;
        std::multimap<std::string, TextureHandle> sharedTexturesByView_;
        // deferredTicket (M7.9.4c): a staged revision's acquisition. A new
        // texture uploads with deferred visibility, and the ticket grows to
        // cover it (or a reused texture still deferred). Without it, a
        // reused texture still deferred is made visible from the next frame.
        [[nodiscard]] MaterialTextureBinding acquireSharedTexture(
            const CookedModelTextureView& view, const SamplerDesc& sampler,
            bool progressive, uint64_t* deferredTicket = nullptr);
        // M7.9.4d: the texture of a cooked view, its registration as a
        // shared texture (one reference; freed if registration throws), and
        // whether one is resident.
        [[nodiscard]] static TextureDesc sharedTextureDesc(
            const CookedModelTextureView& view, const SamplerDesc& sampler) noexcept;
        [[nodiscard]] MaterialTextureBinding registerSharedTexture(
            const CookedModelTextureView& view, const SamplerDesc& sampler,
            TextureHandle texture, uint64_t deferredTicket);
        [[nodiscard]] bool sharedTextureResident(
            const CookedModelTextureView& view, const SamplerDesc& sampler) const;
        // A progressive texture's levels not yet uploaded: the payload prefix
        // [0, firstUploadedLevel) in upload order, dropped as levels upload.
        struct TextureStream {
            TextureHandle texture;
            TextureDesc desc;
            std::vector<std::byte> levels;
            uint32_t firstUploadedLevel = 0;
        };
        std::vector<TextureStream> textureStreams_;
        bool progressiveTextures_ = false;
        uint32_t progressiveTailMaxDimension_ = 128;
        // M7.9.3d.2: a staged revision's geometry, converted on a worker
        // (with the LOD residency floor applied) and uploaded to its own
        // arena before the swap.
        struct PreparedModelGeometry {
            RuntimeModelCpuData data;
            RuntimeModelLodResidencyStats lodResidency;
            GeometryArenaAllocation arena;
            // M7.9.3e: the arena is reserved, then uploaded in parts; the
            // next part starts at uploadOffset of uploadStream.
            GeometryArenaStream uploadStream = GeometryArenaStream::Vertex;
            uint64_t uploadOffset = 0;
            bool uploaded = false;
            // M7.9.4b: `arena` is the resident model's, which the revision
            // keeps; it is never freed through this revision.
            bool borrowedArena = false;
        };
        // The CPU geometry conversion (makeRuntimeModelCpuData) of a staged
        // revision, a Normal task on the engine task system (inline without
        // one).
        class StagedGeometryJob final : public Tasks::TaskSet {
        public:
            StagedGeometryJob(std::shared_ptr<const CookedModelProductData> product,
                TransparencyExecutionMode mode) noexcept
                : TaskSet(Tasks::TaskPriority::Normal, 1, 1,
                    "asset.staged_revision.geometry"),
                  product_(std::move(product)), mode_(mode) {}
            void runInline() { run(); }
            RuntimeModelCpuResult result;
            std::string diagnostic;

        private:
            void execute(Tasks::TaskRange, uint32_t) override { run(); }
            void run() noexcept;
            std::shared_ptr<const CookedModelProductData> product_;
            TransparencyExecutionMode mode_;
        };
        // M7.9.3d: a revision waiting for its new textures and geometry.
        // `references` are the shared textures it holds (reused and
        // uploaded); `pending` are the (texture view, sampler) pairs still to
        // upload, in order; `geometry` is set once the job's result is
        // uploaded.
        struct StagedRevision {
            AssetGuid assetGuid;
            std::shared_ptr<const CookedArtifact> artifact;
            std::shared_ptr<const CookedModelProductData> product;
            std::vector<std::pair<uint32_t, SamplerDesc>> pending;
            // M7.9.4d: the front pending texture, uploading in parts: levels
            // [firstUploadedLevel, mipLevels) are in. Private to the revision
            // until its last part, then a shared texture.
            struct PartialTexture {
                TextureHandle texture;
                TextureDesc desc;
                uint32_t firstUploadedLevel = 0;
            };
            std::optional<PartialTexture> partial;
            std::vector<TextureHandle> references;
            std::unique_ptr<StagedGeometryJob> geometryJob;
            std::optional<PreparedModelGeometry> geometry;
            // M7.9.4b: the resident model has this revision's geometry
            // identity; no arena is reserved or uploaded, the swap keeps the
            // resident one (and uploads, should the resident have changed).
            bool reuseGeometry = false;
            // M7.9.4c: its textures and arena parts upload with deferred
            // visibility; it swaps once the backend reports this ticket
            // visible, so no frame waits on its uploads.
            uint64_t uploadTicket = 0;
            bool ready = false;
        };
        // Drops the last references to a swapped revision's cooked data
        // (hundreds of MiB for a dense model) on a worker, off the frame.
        class CookedDataReleaseJob final : public Tasks::TaskSet {
        public:
            CookedDataReleaseJob(std::shared_ptr<const CookedArtifact> artifact,
                std::shared_ptr<const CookedModelProductData> product) noexcept
                : TaskSet(Tasks::TaskPriority::Background, 1, 1,
                    "asset.staged_revision.release"),
                  artifact_(std::move(artifact)), product_(std::move(product)) {}

        private:
            void execute(Tasks::TaskRange, uint32_t) override {
                product_.reset();
                artifact_.reset();
            }
            std::shared_ptr<const CookedArtifact> artifact_;
            std::shared_ptr<const CookedModelProductData> product_;
        };
        Tasks::TaskSystem* tasks_ = nullptr;
        // Geometry jobs of cancelled revisions and release jobs, kept until
        // they finish running.
        std::vector<std::unique_ptr<Tasks::TaskSet>> backgroundJobs_;
        // Releases a swapped revision's cooked data on a worker (inline
        // without a task system).
        void releaseCookedData(StagedRevision& staged) noexcept;
        // Releases a staged revision's textures and arena and retires its job.
        void discardStagedRevision(StagedRevision& staged) noexcept;
        std::vector<StagedRevision> stagedRevisions_;
        std::vector<StagedRevisionFailure> stagedRevisionFailures_;
        void cancelStagedRevision(AssetGuid assetGuid);
        // M7.9.4b: the identity of the runtime geometry an artifact converts
        // to: the recorded checksums of the sections makeRuntimeModelCpuData
        // reads, with this manager's conversion inputs. Empty when a
        // section has no recorded checksum (an artifact built in memory).
        [[nodiscard]] std::string geometryIdentityOf(const CookedArtifact& artifact) const;
        // makeRuntimeModelCpuData with the LOD residency floor applied.
        [[nodiscard]] PreparedModelGeometry convertModelGeometry(
            const CookedModelProductData& product) const;
        // The swap of replaceSelfContainedModelFromCookedProduct, without
        // cancelling a staged revision; `prepared` (consumed) replaces the
        // geometry conversion and upload.
        std::shared_ptr<ModelAsset> replaceResidentModel(
            const CookedArtifact& artifact, const CookedModelProductData& product,
            PreparedModelGeometry* prepared = nullptr);
        // Releases a model's textures: shared ones lose a reference, others
        // (its fallbacks) are freed.
        void releaseModelTextures(std::span<const TextureHandle> textures);
        std::map<AssetGuid, MaterialPreview> materialPreviews_;
        MaterialPreviewCompileQueue previewCompiler_;
        uint64_t previewRequestSerial_ = 0;
        TransparencyExecutionMode runtimeTransparencyExecutionMode_ =
            TransparencyExecutionMode::Classified;
        uint32_t minimumResidentLodLevel_ = 0;
        bool clusterGeometryEnabled_ = false;
        uint64_t clusterPageBudgetBytes_ = 0;
        // M8b.4: the streamer, and the page tables of each streamed arena
        // (keyed by the arena's first geometry handle).
        ClusterPageStreamer clusterPages_;
        std::unordered_map<uint32_t, std::vector<uint32_t>> clusterPageTables_;
        void attachClusterStreams(const RuntimeModelCpuData& geometry,
            const GeometryArenaAllocation& allocation);
        void freeModelArena(std::span<const GeometryHandle> primitiveGeometry);

        std::unordered_map<AssetGuid, std::shared_ptr<ModelAsset>, AssetGuidHash>
            cookedModelCache;
        std::unordered_map<const ModelAsset*, std::vector<MaterialProvenance>>
            materialProvenanceCache;
        struct EditorThumbnailEntry {
            TextureHandle texture;
            uint64_t lastUseSerial = 0;
        };
        std::map<AssetGuid, EditorThumbnailEntry>
            editorThumbnails_;
        std::vector<TextureHandle> ownedEnvironmentTextures_;
        std::optional<AssetGuid>
            editorDetailThumbnailGuid_;
        EditorThumbnailEntry
            editorDetailThumbnail_;
        uint64_t editorThumbnailSerial_ = 0;
        static constexpr size_t
            EditorThumbnailCapacity = 512;
        [[nodiscard]] std::optional<AssetGuid>
            publishEditorThumbnailInternal(
                AssetGuid assetGuid,
                uint32_t width,
                uint32_t height,
                std::span<const std::byte> rgba8,
                bool detail);

        std::shared_ptr<ModelAsset>
            loadCompleteModelFromCookedProduct(
                const CookedArtifact& artifact,
                const CookedModelProductData& product,
                std::span<const RuntimeTextureViewBinding>
                    textureViews,
                const RuntimeMaterialFallbacks& fallbacks,
                bool notifyLoaded,
                PreparedModelGeometry* prepared = nullptr);
        // progressive: a first publication may stream its textures.
        std::shared_ptr<ModelAsset>
            loadSelfContainedModelFromCookedProduct(
                const CookedArtifact& artifact,
                const CookedModelProductData& product,
                bool progressive = true,
                PreparedModelGeometry* prepared = nullptr);

        // All texture creation functions now return the RHI tickets
        TextureHandle createDefaultTexture();
        TextureHandle createDefaultNormalTexture();
        TextureHandle createDefaultPbrTexture();

        void uploadToGPU(ModelAsset* asset, const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices);
        void uploadArenaToGPU(ModelAsset* asset,
            const RuntimeModelCpuData& geometry);
        // uploadArenaToGPU's two halves (M7.9.3d.2 stages the first).
        [[nodiscard]] GeometryArenaAllocation allocateModelArena(
            const RuntimeModelCpuData& geometry);
        // The arena without its bytes, which a staged revision uploads in
        // parts (M7.9.3e).
        [[nodiscard]] GeometryArenaAllocation reserveModelArena(
            const RuntimeModelCpuData& geometry);
        // ownsAllocation: free the allocation should assignment fail (not
        // for a borrowed resident arena).
        void assignModelArena(ModelAsset* asset, const RuntimeModelCpuData& geometry,
            GeometryArenaAllocation allocation, bool ownsAllocation = true);
    };

} // namespace Iridium
