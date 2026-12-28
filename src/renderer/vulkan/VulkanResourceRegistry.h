#pragma once

// M7R R3c.0: geometry/texture/material vaults, the sampler cache, the
// indexed material texture table and the canonical material buffers, moved
// out of VulkanVertexBackend unchanged. The backend's IRenderBackend
// resource methods forward here; feature owners resolve handles through it.

#include "renderer/rhi/IRenderBackend.h"
#include "renderer/rhi/ResourcePool.h"

#include "VulkanFrameScheduler.h"
#include "VulkanGeometryAddresses.h"
#include "VulkanIndexedTextureTable.h"
#include "VulkanResourceAllocator.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Iridium {

    class CpuProfiler;
    class VulkanPipelineLibrary;
    class VulkanUploadContext;

    struct VulkanGeometryPayload {
        VulkanBufferResource vertexBuffer;
        VulkanBufferResource indexBuffer;
        VulkanBufferResource arenaUInt16IndexBuffer;
        VulkanBufferResource arenaUInt32IndexBuffer;
        VkDeviceSize vertexOffset = 0;
        uint32_t indexCount = 0;
        IndexFormat indexFormat = IndexFormat::UInt32;
        bool arenaAllocation = false;
        bool ownsArenaBuffers = false;
        // M7.11a: the stream addresses a geometry record's draw refers to
        // (vertex buffer base; the index stream's base). Zero without buffer
        // device addresses.
        VulkanGeometryAddresses addresses{};
        // M8.3: the arena's cluster stream and this primitive's place in it.
        VulkanBufferResource arenaClusterBuffer;
        VulkanGeometryClusterAddress clusters{};
        // M8.8 candidate: the compact copy of the vertex stream
        // (CompactVertex.h) that `addresses.vertices` names (bit 0 set) when
        // the registry builds one. `compactCarry` holds the head of a vertex
        // an arena upload part ended inside.
        VulkanBufferResource compactVertexBuffer;
        std::array<std::byte, 72> compactCarry{};
        uint32_t compactCarryBytes = 0;
    };

    struct VulkanTexturePayload {
        VulkanImageResource image;
        VkSampler sampler = VK_NULL_HANDLE;
        uint32_t samplerCacheIndex = UINT32_MAX;
        VkDescriptorSet editorDescriptor = VK_NULL_HANDLE;
        TextureFormat format = TextureFormat::RGBA8_UNorm;
        uint32_t width = 0;
        uint32_t height = 0;
        bool retired = false;
        // M7.9.3 progressive textures: the view over the resident levels while
        // the finest level is not resident (null once every level is), the
        // finest level that view starts at, and the finest level uploaded so
        // far (ahead of the view until the next frame acquires the upload).
        VkImageView residentView = VK_NULL_HANDLE;
        uint32_t firstResidentLevel = 0;
        uint32_t firstUploadedLevel = 0;

        // The view material slots and editor previews sample.
        [[nodiscard]] VkImageView sampledView() const noexcept {
            return residentView != VK_NULL_HANDLE ? residentView : image.view;
        }
    };

    struct VulkanMaterialPayload {
        PipelineHandle pipeline;
        PipelineHandle mirroredPipeline;
        RenderQueue renderQueue = RenderQueue::Opaque;
        PackedGpuMaterial packed{};
        uint64_t packedRevision = 0;
        std::array<uint64_t, VulkanFrameScheduler::FramesInFlight>
            uploadedPackedRevisions{};
    };

    class VulkanResourceRegistry final {
    public:
        using GeometryVault = ResourcePool<VulkanGeometryPayload, GeometryHandle>;
        using TextureVault = ResourcePool<VulkanTexturePayload, TextureHandle>;
        using MaterialVault = ResourcePool<VulkanMaterialPayload, MaterialHandle>;

        struct Services {
            VkDevice device = VK_NULL_HANDLE;
            VulkanResourceAllocator* allocator = nullptr;
            VulkanUploadContext* uploads = nullptr;
            VulkanFrameScheduler* scheduler = nullptr;
            VulkanPipelineLibrary* pipelines = nullptr;
            CpuProfiler* profiler = nullptr;
            // The backend's open-frame flag (growth is frame-boundary only).
            const bool* frameOpen = nullptr;
            // M7-AF: VkPhysicalDeviceLimits::maxSamplerAnisotropy and the
            // requested texture-quality anisotropy level.
            float maxSamplerAnisotropy = 1.0f;
            uint32_t textureAnisotropy = 1;
        };

        VulkanResourceRegistry() = default;
        VulkanResourceRegistry(const VulkanResourceRegistry&) = delete;
        VulkanResourceRegistry& operator=(const VulkanResourceRegistry&) = delete;

        void init(const Services& services);
        // Releases an editor-bridge descriptor when a retired texture is
        // finally destroyed; the registry itself has no editor dependency.
        void setEditorDescriptorRelease(void* owner,
            void (*release)(void* owner, VkDescriptorSet descriptor)) noexcept {
            editorReleaseOwner_ = owner;
            editorRelease_ = release;
        }

        // M7.11a: the stream addresses of a live geometry handle (as the
        // ADR-0014 geometry record's storage.x carries it); zero otherwise.
        [[nodiscard]] VulkanGeometryClusterAddress geometryClusters(
            uint32_t legacyGeometryId) const noexcept;
        [[nodiscard]] VulkanGeometryAddresses geometryAddresses(
            uint32_t legacyGeometryId) const noexcept;
        [[nodiscard]] GeometryVault& geometries() noexcept { return geometryVault_; }
        [[nodiscard]] const GeometryVault& geometries() const noexcept { return geometryVault_; }
        [[nodiscard]] TextureVault& textures() noexcept { return textureVault_; }
        [[nodiscard]] const TextureVault& textures() const noexcept { return textureVault_; }
        [[nodiscard]] MaterialVault& materials() noexcept { return materialVault_; }
        [[nodiscard]] const MaterialVault& materials() const noexcept { return materialVault_; }
        [[nodiscard]] VulkanIndexedTextureTable& textureTable() noexcept {
            return indexedTextureTable_;
        }
        [[nodiscard]] const VulkanIndexedTextureTable& textureTable() const noexcept {
            return indexedTextureTable_;
        }

        GeometryHandle allocateGeometry(const GeometryDesc& desc,
            std::span<const std::byte> vertexBytes,
            std::span<const std::byte> indexBytes);
        void freeGeometry(GeometryHandle handle);
        GeometryArenaAllocation allocateGeometryArena(uint32_t vertexStride,
            std::span<const std::byte> vertexBytes,
            const GeometryArenaData& arena);
        void freeGeometryArena(std::span<const GeometryHandle> primitiveGeometry);
        GeometryArenaAllocation reserveGeometryArena(uint32_t vertexStride,
            const GeometryArenaData& arena);
        void uploadGeometryArenaBytes(std::span<const GeometryHandle> primitiveGeometry,
            GeometryArenaStream stream, uint64_t byteOffset,
            std::span<const std::byte> bytes);

        TextureHandle allocateTexture(const TextureDesc& desc,
            std::span<const std::byte> pixelBytes);
        TextureHandle allocateTextureLevels(const TextureDesc& desc,
            uint32_t firstResidentLevel, std::span<const std::byte> levelBytes);
        void uploadTextureLevels(TextureHandle handle, uint32_t firstLevel,
            std::span<const std::byte> levelBytes);
        void freeTexture(TextureHandle handle);
        // M7.9.3, around VulkanUploadContext::submitAsync and recordFrameAcquires
        // in beginFrame: level uploads enqueued before the submit are sealed,
        // and once the frame has recorded their acquires their textures' slots
        // move to the new levels (a mid-frame switch could sample levels the
        // frame has not acquired).
        void sealTextureResidency();
        void applyTextureResidency();

        MaterialBinding allocateCanonicalMaterial(const CanonicalMaterialAsset& asset);
        void updateCanonicalMaterial(MaterialHandle handle,
            const PackedGpuMaterial& material);
        void freeMaterial(MaterialHandle handle);
        // M9d D4, D5: IRenderBackend::setMaterialProjectSettings.
        void setMaterialProjectSettings(const MaterialProjectSettings& settings);
        // M7R R5c.1: advances whenever a material payload is allocated,
        // updated or freed. Consumers that derive content from material state
        // (the caster revisions) re-read it only when this value moves.
        [[nodiscard]] uint64_t materialRevision() const noexcept {
            return materialRevision_;
        }

        // Canonical material table (one host-visible buffer per frame slot).
        // M8.8 candidate, before any geometry exists: every canonical vertex
        // stream also gets a compact copy, and the address table names it.
        void setCompactVertexStream(bool enabled) noexcept { compactVertexStream_ = enabled; }
        void setMaterialTableMaximumCapacity(uint32_t maximumCapacity) noexcept {
            canonicalMaterialMaximumCapacity_ = maximumCapacity;
        }
        // M7R R4c.2: a slot that is not in flight swaps at once; an in-flight
        // slot keeps its table until swapRetiredSlot (no drain).
        void createCanonicalMaterialBuffers(uint32_t capacity);
        // At `slot`'s retirement: installs its parked material table and
        // rebinds the slot's material set. True when the slot changed.
        bool swapRetiredSlot(uint32_t slot);
        [[nodiscard]] bool slotSwapPending(uint32_t slot) const noexcept {
            return pendingMaterialSlots_[slot];
        }
        void ensureCanonicalMaterialCapacity(uint32_t requiredCapacity);
        void uploadCanonicalMaterialsForFrame(uint32_t frameIndex);
        [[nodiscard]] uint32_t materialTableCapacity() const noexcept {
            return canonicalMaterialCapacity_;
        }
        [[nodiscard]] uint32_t materialTableMaximumCapacity() const noexcept {
            return canonicalMaterialMaximumCapacity_;
        }
        // Binds the frame's indexed material sets at set 1 of `layout`.
        void bindMaterialDescriptors(VkCommandBuffer commandBuffer,
            uint32_t frameIndex, VkPipelineLayout layout) const;

        [[nodiscard]] uint32_t acquireSampler(const SamplerDesc& desc);
        void releaseSampler(uint32_t cacheIndex) noexcept;
        // M7-AF: between frames, applies a new texture-quality anisotropy
        // level (clamped to the device) and returns the effective level.
        // Live TextureQuality textures move to samplers of the new level;
        // their descriptor slots follow through the fence-safe shadow table,
        // and replaced samplers stay cached (in-flight frames and editor
        // descriptors may still reference them) until shutdown.
        uint32_t setTextureAnisotropy(uint32_t requested);
        [[nodiscard]] uint32_t textureAnisotropy() const noexcept {
            return textureAnisotropy_;
        }
        [[nodiscard]] uint64_t liveSamplerCount() const noexcept;
        [[nodiscard]] uint64_t cachedSamplerCount() const noexcept {
            return samplerCache_.size();
        }
        [[nodiscard]] uint64_t retiredTextureCount() const noexcept {
            return retiredTextureCount_;
        }

        // After device idle: destroys every payload's buffers and images, the
        // sampler cache and the material buffers (the table is cleaned up
        // separately, after the layouts that reference it).
        void destroyResources() noexcept;
        void reset() noexcept;

    private:
        // M7.11a: storage and device-address usage for geometry buffers when
        // the device has buffer device addresses.
        [[nodiscard]] VkBufferUsageFlags geometryShaderReadUsage() const noexcept;
        // M8.8: the compact stream for `vertexBytes` of canonical vertices
        // (invalid when the candidate is off, the stride is not the canonical
        // one or the device has no buffer addresses), and its marked address.
        [[nodiscard]] VulkanBufferResource createCompactVertexBuffer(
            uint32_t vertexStride, uint64_t vertexBytes);
        [[nodiscard]] VkDeviceAddress compactVertexAddress(
            const VulkanBufferResource& buffer) const;
        // Encodes the canonical vertices that the bytes [byteOffset,
        // byteOffset + bytes.size()) of the stream complete, in upload order.
        void uploadCompactVertices(VulkanGeometryPayload& buffers, uint64_t byteOffset,
            std::span<const std::byte> bytes);
        bool compactVertexStream_ = false;
        struct CachedSampler {
            SamplerDesc desc{};
            // The resolved anisotropy level (1 = off) the sampler was made with.
            uint32_t anisotropy = 1;
            VkSampler sampler = VK_NULL_HANDLE;
            uint32_t referenceCount = 0;
        };

        // A failed allocation: frees its handles and buffers at once (nothing
        // has drawn them).
        void destroyGeometryArenaNow(const GeometryArenaAllocation& allocation) noexcept;
        void cleanupSamplerCache() noexcept;
        // Deletion-queue callback of freeTexture (R4c.1).
        static void releaseRetiredTexture(void* user,
            const VulkanDeletionArguments& arguments);
        static void releaseEditorDescriptor(void* user,
            const VulkanDeletionArguments& arguments);
        struct TextureResidencySwitch {
            TextureHandle handle;
            VkImageView view = VK_NULL_HANDLE;
            uint32_t firstLevel = 0;
        };
        [[nodiscard]] VulkanTexturePayload createTexturePayload(const TextureDesc& desc);
        [[nodiscard]] TextureHandle registerTexture(VulkanTexturePayload& payload);
        [[nodiscard]] VkImageView createLevelView(const VulkanImageResource& image,
            uint32_t firstLevel) const;
        void writeTextureSlot(TextureHandle handle, const VulkanTexturePayload& payload);
        [[nodiscard]] bool frameOpen() const noexcept {
            return frameOpen_ != nullptr && *frameOpen_;
        }

        VkDevice device_ = VK_NULL_HANDLE;
        VulkanResourceAllocator* allocator_ = nullptr;
        VulkanUploadContext* uploads_ = nullptr;
        VulkanFrameScheduler* scheduler_ = nullptr;
        VulkanPipelineLibrary* pipelines_ = nullptr;
        CpuProfiler* profiler_ = nullptr;
        const bool* frameOpen_ = nullptr;
        float maxSamplerAnisotropy_ = 1.0f;
        uint32_t textureAnisotropy_ = 1;
        void* editorReleaseOwner_ = nullptr;
        void (*editorRelease_)(void* owner, VkDescriptorSet descriptor) = nullptr;

        GeometryVault geometryVault_;
        TextureVault textureVault_;
        MaterialVault materialVault_;
        MaterialProjectSettings materialProjectSettings_{};
        std::vector<CachedSampler> samplerCache_;
        uint64_t retiredTextureCount_ = 0;
        std::vector<TextureResidencySwitch> pendingResidency_;
        std::vector<TextureResidencySwitch> sealedResidency_;
        VulkanIndexedTextureTable indexedTextureTable_;
        std::array<VulkanBufferResource, VulkanFrameScheduler::FramesInFlight>
            canonicalMaterialBuffers_{};
        std::array<VulkanBufferResource, VulkanFrameScheduler::FramesInFlight>
            pendingMaterialBuffers_{};
        std::array<bool, VulkanFrameScheduler::FramesInFlight>
            pendingMaterialSlots_{};
        uint32_t canonicalMaterialCapacity_ = 0;
        uint32_t canonicalMaterialMaximumCapacity_ = 0;
        uint64_t materialRevision_ = 1;
    };

} // namespace Iridium
