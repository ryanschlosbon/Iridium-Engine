#pragma once

// M9c C8: depth of field, the feature owner of "post.depth-of-field.setup" and
// "post.depth-of-field.gather" (compute) and their transients: "depth-of-field.coc"
// (R16F signed circle-of-confusion radius, scene extent), ".half-color" /
// ".quarter-color" (RGBA16F prefiltered colour), ".tile-max" / ".neighbor-max" (RG16F
// largest near and far radius per K x K tile) and ".color" (RGBA16F, scene extent).
// Setup runs depth_of_field_setup.comp three times (circle of confusion and tiles ->
// prefilter -> neighbour max, barriers between); the gather runs
// depth_of_field_gather.comp. It reads the resolved colour (after TAA and exposure
// metering, D-C8a / D-C8c) and depth; motion blur (or bloom and the output) reads its
// colour.
//
// C8c (Optimized quality): "post.depth-of-field.gather-half" first gathers strongly
// defocused pixels at half resolution into ".half-defocused" (RGBA16F: colour, the block's
// circle of confusion) with the gather shader's half variant; the gather then runs its
// composite variant, which upsamples that result by circle of confusion where a pixel is
// strongly defocused and gathers the rest at full resolution.
//
// The lens is staged per frame from the view camera's true settings (thin lens: f-number,
// focus distance, sensor height, aperture blades) and the projection (the focal length
// that gives its field of view on that sensor). Without them the radius is zero and the
// gather copies its input. Disabled, nothing is declared or created.

#include "VulkanFeatureContext.h"
#include "VulkanFrameScheduler.h"
#include "VulkanRenderGraphExecutor.h"

#include "renderer/rhi/RenderBackendConfig.h"

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>

namespace Iridium {

    class VulkanDepthOfFieldFeature final : public IVulkanFeature {
    public:
        VulkanDepthOfFieldFeature() = default;
        VulkanDepthOfFieldFeature(const VulkanDepthOfFieldFeature&) = delete;
        VulkanDepthOfFieldFeature& operator=(const VulkanDepthOfFieldFeature&) = delete;

        // Before create(), and between frames (enabled / maxRadiusPixels shape the
        // graph: the backend rebuilds it; the rest applies next frame).
        void configure(const DepthOfFieldSettings& settings) noexcept { settings_ = settings; }
        [[nodiscard]] const DepthOfFieldSettings& settings() const noexcept { return settings_; }
        [[nodiscard]] bool graphEnabled() const noexcept { return settings_.enabled; }
        [[nodiscard]] uint32_t tileSize() const noexcept;
        // Per frame: the view camera's lens, the view's unjittered projection (its
        // field of view) and the view's global set.
        void stageFrame(const PhysicalDepthOfFieldInputs& physical, const glm::mat4& projection,
            uint32_t temporalIndex, VkDescriptorSet globalSet) noexcept;

        // The aperture shape's area at unit circumradius (pi for a circle).
        [[nodiscard]] static float apertureArea(int32_t blades, float curvature) noexcept;

        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds& ids) override;
        void registerPasses(VulkanRenderGraphExecutor& graph) override;
        void onGraphReleased() override;
        void destroy() noexcept override;

        [[nodiscard]] bool active() const noexcept { return gatherPass_.isValid(); }

    private:
        static void executeSetup(void* owner, VulkanPassContext& context);
        static void executeGather(void* owner, VulkanPassContext& context);
        static void executeGatherHalf(void* owner, VulkanPassContext& context);
        void recordGather(VulkanPassContext& context, bool half);
        void createPipelines();
        void destroyPipelines() noexcept;

        const VulkanFeatureContext* context_ = nullptr;
        DepthOfFieldSettings settings_{};
        PhysicalDepthOfFieldInputs lens_{};
        float projectionScale_ = 1.0f;   // |projection[1][1]| = cot(vertical FOV / 2)
        uint32_t temporalIndex_ = 0;     // the jitter sequence index (noise before TAA)
        bool temporalNoise_ = false;     // C8b: runs before TAA
        float apertureArea_ = 3.14159265f;
        int32_t areaBlades_ = 0;
        float areaCurvature_ = 0.0f;
        VkDescriptorSet globalSet_ = VK_NULL_HANDLE;
        VkDescriptorSetLayout setupLayout_ = VK_NULL_HANDLE;
        VkDescriptorSetLayout gatherLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout setupPipelineLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout gatherPipelineLayout_ = VK_NULL_HANDLE;
        VkPipeline setupPipeline_ = VK_NULL_HANDLE;
        VkPipeline gatherPipeline_ = VK_NULL_HANDLE;
        VkPipeline gatherHalfPipeline_ = VK_NULL_HANDLE;       // C8c: Optimized
        VkPipeline gatherCompositePipeline_ = VK_NULL_HANDLE;  // C8c: Optimized
        VkSampler pointSampler_ = VK_NULL_HANDLE;
        VkSampler linearSampler_ = VK_NULL_HANDLE;
        std::array<VkDescriptorSet, VulkanFrameScheduler::FramesInFlight> setupSets_{};
        std::array<VkDescriptorSet, VulkanFrameScheduler::FramesInFlight> gatherSets_{};
        std::array<VkDescriptorSet, VulkanFrameScheduler::FramesInFlight> gatherHalfSets_{};
        RenderGraph::PassId setupPass_{};
        RenderGraph::PassId gatherPass_{};
        RenderGraph::PassId gatherHalfPass_{};
        RenderGraph::GraphResourceId sceneColor_{};
        RenderGraph::GraphResourceId depth_{};
        RenderGraph::GraphResourceId coc_{};
        RenderGraph::GraphResourceId halfColor_{};
        RenderGraph::GraphResourceId quarterColor_{};
        RenderGraph::GraphResourceId tileMax_{};
        RenderGraph::GraphResourceId neighborMax_{};
        RenderGraph::GraphResourceId defocused_{};
        RenderGraph::GraphResourceId halfDefocused_{};
    };

} // namespace Iridium
