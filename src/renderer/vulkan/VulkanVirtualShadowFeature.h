#pragma once

// M7.8 / ADR-0022: virtual shadow maps as a feature owner. M7.8.1 builds the
// residency half: the page table, the physical page records and the compute passes
// that mark pages from depth, age and order the pool, allocate, publish and
// propagate (ADR-0022 section 4). Nothing is drawn into pages and nothing samples
// them yet (M7.8.2, M7.8.3), so the image does not change.
//
// Nothing is allocated and no pass runs unless the project selects the virtual
// representation. Registers "shadow.virtual.residency" (after the deferred depth,
// before lighting; gpu.shadow.virtual.residency) and "shadow.virtual.mark-late"
// (after the opaque forward pass: forward receivers request pages for the next
// frame; it also copies the statistics block).
//
// The persistent buffers are owner-managed (one copy, updated in command order);
// the graph's tracked external buffers are per frame slot. Barriers between the
// owner's dispatches are recorded here; the graph orders the passes and moves the
// scene depth. The only readback is the statistics block: one small host-cached
// buffer per frame slot, read after the slot retires.

#include "VulkanFeatureContext.h"
#include "VulkanFrameScheduler.h"
#include "VulkanIndirectCullerShared.h"
#include "VulkanRenderGraphExecutor.h"
#include "VulkanSceneDescriptors.h"
#include "VulkanResourceAllocator.h"
#include "renderer/rhi/RenderFrame.h"
#include "renderer/rhi/ShadowSettings.h"
#include "renderer/rhi/ShadowTypes.h"
#include "renderer/rhi/VirtualShadowPages.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Iridium {

    class VulkanClusterGeometryFeature;

    class VulkanVirtualShadowFeature final : public IVulkanFeature {
    public:
        static constexpr uint32_t FrameCount = VulkanFrameScheduler::FramesInFlight;
        // Map slots [0, MaxClipLevels) hold the shadowed directional light's clip
        // levels: slot i is level firstClipLevel + i.
        static constexpr uint32_t DirectionalFirstSlot = 0;

        VulkanVirtualShadowFeature() = default;
        VulkanVirtualShadowFeature(const VulkanVirtualShadowFeature&) = delete;
        VulkanVirtualShadowFeature& operator=(const VulkanVirtualShadowFeature&) = delete;

        // Before create(): the project's policy (pool, slots and representation are
        // fixed for the process) and the directional coverage distance.
        void configure(const VirtualShadowSettings& settings,
            float directionalMaximumDistanceMeters) noexcept;
        [[nodiscard]] bool enabled() const noexcept { return enabled_; }
        // M7.8.2d: after both features' create(): clustered primitives are drawn
        // into pages as clusters (the feature's Virtual caster set); the rest stay
        // indexed casters.
        void attachClusterGeometry(VulkanClusterGeometryFeature& clusters);
        // The pool image's extent in texels (zero when disabled).
        [[nodiscard]] VkExtent2D poolExtent() const noexcept {
            if (!enabled_) return {};
            const VirtualShadow::PoolGrid grid = VirtualShadow::poolGrid(settings_.poolPages);
            return { grid.tilesPerRow * VirtualShadow::PageTexels,
                grid.tileRows * VirtualShadow::PageTexels };
        }

        // IVulkanFeature
        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds& ids) override;
        void registerPasses(VulkanRenderGraphExecutor& graph) override;
        void onFrameSlotRetired(uint32_t frameIndex) override;
        void destroy() noexcept override;

        // Stages the frame: the first shadowed directional light's clip levels
        // around the camera. Called where directional shadows are submitted; the
        // passes run when a later owner drains through them.
        // `casterRevision` changes when any shadow caster moved or changed.
        void stage(std::span<const DirectionalShadowFramePacket> shadows,
            const ShadowCasterSubmission& casters, uint64_t casterRevision);

        // What the lighting set binds at 32 to 35 (include/vsm_sample.glsl). With
        // the representation off: `fallbackImage` (any sampled D32 image) and a
        // zeroed buffer, whose header says "no levels".
        [[nodiscard]] VulkanVirtualShadowDescriptors sampleDescriptors(
            const VkDescriptorImageInfo& fallbackImage) const noexcept;

        // The statistics of the most recently retired frame.
        [[nodiscard]] const VirtualShadow::Statistics& statistics() const noexcept {
            return statistics_;
        }

    private:
        enum Pipeline : uint32_t {
            Mark, Age, Finalize, Requests, Allocate, Dirty, Publish, Propagate, Casters,
            CasterFinalize, RasterMap, PipelineCount
        };

        static bool active(void* owner, const VulkanFrameRecordContext& frame);
        static void executeResidency(void* owner, VulkanPassContext& context);
        static void executeRaster(void* owner, VulkanPassContext& context);
        static void executePublish(void* owner, VulkanPassContext& context);
        void createRasterPipelines();
        void stageCasters(std::span<const uint32_t> indexedPrimitives,
            const ShadowCasterSubmission& casters, uint32_t frameIndex);
        void recordCasterCompaction(VkCommandBuffer cmd, uint32_t frameIndex);
        void recordCasterDraws(VkCommandBuffer cmd, uint32_t frameIndex);
        static void executeMarkLate(void* owner, VulkanPassContext& context);

        void bindDepth(uint32_t slot);
        void recordMark(VkCommandBuffer cmd, uint32_t slot, VkExtent2D extent,
            uint32_t stampFrame);
        void barrier(VkCommandBuffer cmd, VkPipelineStageFlags source, VkAccessFlags sourceAccess,
            VkPipelineStageFlags destination, VkAccessFlags destinationAccess) const;

        const VulkanFeatureContext* context_ = nullptr;
        bool enabled_ = false;
        VirtualShadowSettings settings_{};
        float coverageMeters_ = 250.0f;
        VirtualShadow::WorkLayout layout_{};

        RenderGraph::PassId residencyPass_{};
        RenderGraph::PassId markLatePass_{};
        RenderGraph::PassId rasterPass_{};
        RenderGraph::PassId publishPass_{};
        RenderGraph::GraphResourceId poolResource_{};

        // The physical pool: one D32 image of 128-texel tiles.
        VulkanImageResource pool_;
        VkPipeline clearPipeline_ = VK_NULL_HANDLE;

        // Indexed casters of the dirty pages (M7.8.2): the candidate table, the
        // per (page, bin) counts with the per-bin draw counts, the indirect
        // commands and their {primitive, page} records. Device-local.
        VulkanBufferResource candidateBuffer_;
        VulkanBufferResource casterCounts_;
        VulkanBufferResource casterCommands_;
        VulkanBufferResource casterRecords_;
        // The pages drawn this frame, per clip level (vsm_raster_map.comp), for
        // the cluster caster selection.
        VulkanBufferResource rasterMap_;
        VulkanClusterGeometryFeature* clusterGeometry_ = nullptr;
        size_t membershipPrimitives_ = 0;
        bool stagedClusters_ = false;    // this frame has cluster casters to select
        // [masked | doubleSided << 1]
        std::array<VkPipeline, 4> casterPipelines_{};
        std::vector<VulkanIndirectBin> bins_;
        std::vector<GpuSceneIndirectCandidate> candidates_;
        std::vector<GpuSceneIndirectCandidate> unsortedCandidates_;
        std::vector<uint32_t> binCursorScratch_;
        std::vector<uint32_t> primitiveBinScratch_;
        uint64_t membershipRevision_ = 0;
        bool membershipKnown_ = false;
        bool castersValid_ = false;      // the caster set can be drawn
        bool candidatesDirty_ = false;   // the table needs uploading
        VirtualShadow::CasterParameters stagedCasters_{};
        uint32_t stagedDirectCasters_ = 0;

        // Persistent, device-local.
        VulkanBufferResource frameBuffer_;     // VsmFrameBlock
        VulkanBufferResource slots_;
        VulkanBufferResource table_;
        VulkanBufferResource stamps_;
        VulkanBufferResource pages_;
        VulkanBufferResource work_;
        VulkanBufferResource stats_;
        // A few zeroed bytes: the lighting set's placeholder when the virtual
        // representation is off (the only allocation in that case).
        VulkanBufferResource nullBuffer_;
        // Per frame slot, host-cached.
        std::array<VulkanBufferResource, FrameCount> readbacks_{};
        std::array<bool, FrameCount> readbackPending_{};

        VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout layoutHandle_ = VK_NULL_HANDLE;
        std::array<VkPipeline, PipelineCount> pipelines_{};
        std::array<VkDescriptorSet, FrameCount> sets_{};
        std::array<VkImageView, FrameCount> depthBindings_{};
        bool initialised_ = false;   // the persistent buffers hold their first values

        // Identity of the directional slots (a change resets them).
        SceneEntityUuid lightOwner_{};
        glm::vec3 lightForward_{ 0.0f };
        uint32_t firstLevel_ = 0;
        uint64_t casterRevision_ = 0;
        bool hadLight_ = false;

        // Staged for the frame's callbacks.
        VirtualShadow::FrameHeader stagedFrame_{};
        std::array<VirtualShadow::SlotRecord, VirtualShadow::MaxClipLevels> stagedSlots_{};
        float stagedFocal_ = 0.0f;
        uint32_t frameCounter_ = 0;
        bool staged_ = false;

        VirtualShadow::Statistics statistics_{};
    };

} // namespace Iridium
