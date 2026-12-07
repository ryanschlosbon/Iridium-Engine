#pragma once

#include <unordered_map>
#include <string>
#include <memory>
#include <functional>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <vector>
#include <nlohmann/json.hpp>
#include "renderer/rhi/Mesh.h"
#include "renderer/rhi/IRenderBackend.h"
#include "renderer/rhi/EditorRenderBridge.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/CookedArtifactResolver.h"
#include "assets/environment/EnvironmentProduct.h"
#include "assets/model/ModelRuntimeProduct.h"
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

    // M7.9.3c: per-tick limits for progressive texture levels. At least one
    // level uploads per tick, so a level larger than the byte budget still
    // makes progress.
    struct TextureStreamingBudget {
        uint64_t bytes = 64ull << 20;
        double cpuMilliseconds = 1.0;
    };

    struct TextureStreamingTick {
        uint64_t uploadedBytes = 0;
        uint32_t levelsUploaded = 0;
        uint32_t texturesCompleted = 0;
        uint32_t failed = 0;
        uint32_t pendingTextures = 0;
        uint64_t pendingBytes = 0;
        double cpuMilliseconds = 0.0;
    };

    class AssetManager {
    public:
        explicit AssetManager(IRenderBackend* renderBackend,
            TransparencyExecutionMode runtimeTransparencyExecutionMode =
                TransparencyExecutionMode::Classified,
            uint32_t minimumResidentLodLevel = 0);
        ~AssetManager();

        // M7.9.3c progressive texture publication. When enabled, a model's
        // first publication uploads each texture's mip tail (levels no larger
        // than tailMaxDimension) with the model and leaves finer levels to
        // streamTextureLevels, coarse to fine across textures. A replacement of
        // a resident model uploads its new textures in full, so a parent
        // revision never shows with streaming children of its own (staged
        // revisions are M7.9.3d). Off by default: tools without a streaming
        // tick load in full.
        void setProgressiveTexturePublication(bool enabled,
            uint32_t tailMaxDimension = 128) noexcept {
            progressiveTextures_ = enabled;
            progressiveTailMaxDimension_ = tailMaxDimension;
        }
        TextureStreamingTick streamTextureLevels(const TextureStreamingBudget& budget);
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
        struct SharedTexture {
            std::string viewKey;
            SamplerDesc sampler;
            MaterialTextureBinding binding;
            uint32_t references = 0;
        };
        std::map<TextureHandle, SharedTexture> sharedTextures_;
        std::multimap<std::string, TextureHandle> sharedTexturesByView_;
        [[nodiscard]] MaterialTextureBinding acquireSharedTexture(
            const CookedModelTextureView& view, const SamplerDesc& sampler,
            bool progressive);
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
        // Releases a model's textures: shared ones lose a reference, others
        // (its fallbacks) are freed.
        void releaseModelTextures(std::span<const TextureHandle> textures);
        std::map<AssetGuid, MaterialPreview> materialPreviews_;
        MaterialPreviewCompileQueue previewCompiler_;
        uint64_t previewRequestSerial_ = 0;
        TransparencyExecutionMode runtimeTransparencyExecutionMode_ =
            TransparencyExecutionMode::Classified;
        uint32_t minimumResidentLodLevel_ = 0;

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
                bool notifyLoaded);
        // progressive: a first publication may stream its textures.
        std::shared_ptr<ModelAsset>
            loadSelfContainedModelFromCookedProduct(
                const CookedArtifact& artifact,
                const CookedModelProductData& product,
                bool progressive = true);

        // All texture creation functions now return the RHI tickets
        TextureHandle createDefaultTexture();
        TextureHandle createDefaultNormalTexture();
        TextureHandle createDefaultPbrTexture();

        void uploadToGPU(ModelAsset* asset, const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices);
        void uploadArenaToGPU(ModelAsset* asset,
            const RuntimeModelCpuData& geometry);
    };

} // namespace Iridium
