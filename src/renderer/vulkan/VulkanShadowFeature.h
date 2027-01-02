#pragma once

// M7R R3c.5: directional shadows as a feature owner. Owns the cascade map
// (render pass, pipelines, per-slot shadow data), its indirect view culler and
// the caster draw loop with the direct fallback. Registers
// "shadow.directional.compact" and "shadow.directional" (gpu.shadow.directional
// after its barriers).
// The lighting set's shadow bindings stay with its owner
// (VulkanDeferredLightingFeature, R3c.8), which reads them through map().

#include "VulkanDirectionalShadowMap.h"
#include "VulkanFeatureContext.h"
#include "VulkanFrameScheduler.h"
#include "VulkanIndirectViewCuller.h"
#include "VulkanRenderGraphExecutor.h"
#include "VulkanShadowCasters.h"
#include "renderer/rhi/IRenderBackend.h"

#include <array>
#include <cstdint>
#include <span>

namespace Iridium {

    class VulkanClusterGeometryFeature;

    class VulkanShadowFeature final : public IVulkanFeature {
    public:
        // M8.7: the virtualized-geometry feature, which draws clustered
        // primitives' shadows as selected clusters. Null: all casters indexed.
        void setClusterGeometry(VulkanClusterGeometryFeature* clusters) noexcept {
            clusterGeometry_ = clusters;
        }
        static constexpr uint32_t FrameCount = VulkanFrameScheduler::FramesInFlight;

        VulkanShadowFeature() = default;
        VulkanShadowFeature(const VulkanShadowFeature&) = delete;
        VulkanShadowFeature& operator=(const VulkanShadowFeature&) = delete;

        // Before create(): map resolution, view settings, the shared caster
        // scratch and the culler setup.
        void configure(uint32_t resolution, const VulkanIndirectViewSettings& settings,
            VulkanCasterScratch& scratch, const VulkanIndirectViewSetup& setup) noexcept {
            resolution_ = resolution;
            settings_ = settings;
            scratch_ = &scratch;
            setup_ = setup;
        }

        // IVulkanFeature
        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds& ids) override;
        void registerPasses(VulkanRenderGraphExecutor& graph) override;
        void destroy() noexcept override;

        // Drain points (see VulkanFeatureContext.h). submit stages the frame's
        // packets and records the compaction and cascades.
        void submit(const ShadowCasterSubmission& casters,
            std::span<const DirectionalShadowFramePacket> shadows);

        // Capacity growth (frame boundary; the caller rebinds the graph's
        // imported buffers afterwards).
        void growIndirectCapacity(uint32_t primitiveCapacity);

        [[nodiscard]] const VulkanDirectionalShadowMap& map() const noexcept { return map_; }
        [[nodiscard]] VulkanIndirectViewCuller& culler() noexcept { return culler_; }

    private:
        static bool compactActive(void* owner, const VulkanFrameRecordContext& frame);
        static void executeCompact(void* owner, VulkanPassContext& context);
        static bool drawActive(void* owner, const VulkanFrameRecordContext& frame);
        static void executeDraw(void* owner, VulkanPassContext& context);

        const VulkanFeatureContext* context_ = nullptr;
        uint32_t resolution_ = 4096;
        VulkanIndirectViewSettings settings_{};
        VulkanCasterScratch* scratch_ = nullptr;
        VulkanIndirectViewSetup setup_{};
        VulkanDirectionalShadowMap map_;
        VulkanIndirectViewCuller culler_;

        RenderGraph::PassId compactPass_{};
        RenderGraph::PassId drawPass_{};

        // Staged for the frame's callbacks (see VulkanFeatureContext.h).
        std::span<const DirectionalShadowFramePacket> stagedShadows_{};
        bool stagedCompact_ = false;
        // M8.7: this frame has cluster casters to select and draw.
        bool stagedClusterSelect_ = false;
        VulkanClusterGeometryFeature* clusterGeometry_ = nullptr;
        bool stagedDraw_ = false;
        bool stagedIndirectValid_ = false;
    };

} // namespace Iridium
