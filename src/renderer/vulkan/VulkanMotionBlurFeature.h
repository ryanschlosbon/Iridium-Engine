#pragma once

// M9c C7: motion blur, the feature owner of "post.motion-blur" (compute) and its
// transients "motion-blur.tile-max" / "motion-blur.neighbor-max" (RG16F, one texel
// per K x K tile) and "motion-blur.color" (RGBA16F, the scene extent). One pass,
// three dispatches of motion_blur.comp with barriers between them: tile max ->
// neighbour max -> gather (McGuire 2012 reconstruction; see the shader). It reads the
// resolved colour (after TAA and exposure metering, D-C7a / D-C8c), depth and the M9
// velocity; bloom and the output transform read its colour. With
// MotionBlurSettings::beforeTemporalAa (and TAA) it reads scene.color instead and the
// TAA resolve reads its colour (C7b); its sampling noise then varies per frame.
//
// The shutter is staged per frame: the physical camera's (shutter time / frame time
// x its strength, when its true settings drive motion blur) or the project's shutter
// angle / 360, times the project strength. Disabled, nothing is declared or created.

#include "VulkanFeatureContext.h"
#include "VulkanFrameScheduler.h"
#include "VulkanRenderGraphExecutor.h"

#include "renderer/rhi/RenderBackendConfig.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>

namespace Iridium {

    class VulkanMotionBlurFeature final : public IVulkanFeature {
    public:
        VulkanMotionBlurFeature() = default;
        VulkanMotionBlurFeature(const VulkanMotionBlurFeature&) = delete;
        VulkanMotionBlurFeature& operator=(const VulkanMotionBlurFeature&) = delete;

        // Before create(), and between frames (enabled / maxRadiusPixels shape the
        // graph: the backend rebuilds it; the rest applies next frame).
        void configure(const MotionBlurSettings& settings) noexcept { settings_ = settings; }
        [[nodiscard]] const MotionBlurSettings& settings() const noexcept { return settings_; }
        [[nodiscard]] bool graphEnabled() const noexcept { return settings_.enabled; }
        [[nodiscard]] uint32_t tileSize() const noexcept;
        // Per frame: the shutter fraction and the view's global set (camera motion of
        // pixels without geometry).
        void stageFrame(const PhysicalMotionBlurInputs& physical, float viewDeltaSeconds,
            VkDescriptorSet globalSet) noexcept;
        // The shutter fraction x strength the last frame used (0: no blur).
        [[nodiscard]] float stagedShutter() const noexcept { return shutter_; }

        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds& ids) override;
        void registerPasses(VulkanRenderGraphExecutor& graph) override;
        void onGraphReleased() override;
        void destroy() noexcept override;

        [[nodiscard]] bool active() const noexcept { return pass_.isValid(); }

    private:
        static void execute(void* owner, VulkanPassContext& context);
        void createPipeline();
        void destroyPipeline() noexcept;

        const VulkanFeatureContext* context_ = nullptr;
        MotionBlurSettings settings_{};
        float shutter_ = 0.0f;
        VkDescriptorSet globalSet_ = VK_NULL_HANDLE;
        VkDescriptorSetLayout descriptorLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
        VkPipeline pipeline_ = VK_NULL_HANDLE;
        VkSampler pointSampler_ = VK_NULL_HANDLE;
        VkSampler linearSampler_ = VK_NULL_HANDLE;      // the colour taps (Full)
        VkSampler optimizedSampler_ = VK_NULL_HANDLE;   // the colour taps (Optimized)
        std::array<VkDescriptorSet, VulkanFrameScheduler::FramesInFlight> sets_{};
        RenderGraph::PassId pass_{};
        RenderGraph::GraphResourceId sceneColor_{};
        RenderGraph::GraphResourceId depth_{};
        RenderGraph::GraphResourceId velocity_{};
        RenderGraph::GraphResourceId tileMax_{};
        RenderGraph::GraphResourceId neighborMax_{};
        RenderGraph::GraphResourceId blurred_{};
        RenderGraph::GraphResourceId packed_{};
        bool temporalNoise_ = false;
    };

} // namespace Iridium
