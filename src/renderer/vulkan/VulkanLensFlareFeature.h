#pragma once

// M9c C9b lens flare: the feature owner of "post.lens-flare.chain" and "post.lens-flare"
// (compute) and their transients "lens-flare.chain" (RGBA16F, a quarter of the scene,
// mipped) and "lens-flare.color" (RGBA16F, the chain's level-0 extent).
//
// lens_flare.comp: the chain pass prefilters the post colour's light above the threshold
// (exposed units) at full resolution into chain level 0 and box-downsamples the coarser
// levels (barriers inside the pass); the flare pass samples the chain in one gather of
// the ghosts (the scene mirrored
// through the optical centre at fixed magnifications, spread over the aperture's shape)
// and the diffraction starburst (spikes along the blade normals). The output transform's
// lens variant adds the flare to the scene before exposure. Declared only while the flare
// is on; otherwise nothing is created.

#include "VulkanFeatureContext.h"
#include "VulkanFrameScheduler.h"
#include "VulkanRenderGraphExecutor.h"

#include "renderer/rhi/RenderBackendConfig.h"

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace Iridium {

    inline constexpr uint32_t LensFlareMaximumLevels = 6;

    // The flare's extent: a quarter of the scene, rounded up.
    [[nodiscard]] constexpr uint32_t lensFlareSize(uint32_t sceneSize) noexcept {
        return (std::max)((sceneSize + 3u) / 4u, 1u);
    }
    // Chain levels: up to six, limited to the chain's full mip count.
    [[nodiscard]] constexpr uint32_t lensFlareChainLevels(uint32_t width, uint32_t height) noexcept {
        uint32_t largest = (std::max)(width, height);
        uint32_t available = 0;
        while (largest != 0u) {
            ++available;
            largest >>= 1u;
        }
        return (std::min)(available, LensFlareMaximumLevels);
    }

    class VulkanLensFlareFeature final : public IVulkanFeature {
    public:
        VulkanLensFlareFeature() = default;
        VulkanLensFlareFeature(const VulkanLensFlareFeature&) = delete;
        VulkanLensFlareFeature& operator=(const VulkanLensFlareFeature&) = delete;

        // Between frames; turning the flare on or off changes the graph.
        void configure(const LensEffectsSettings& settings) noexcept { enabled_ = settings.flare; }
        [[nodiscard]] bool graphEnabled() const noexcept { return enabled_; }
        [[nodiscard]] bool active() const noexcept { return pass_.isValid(); }
        // This frame's flare (volumes applied), the camera's aperture (when its true
        // settings are on) and the manual exposure multiplier (the threshold's units when
        // exposure is manual).
        void stageFrame(const LensEffectsSettings& effective, const PhysicalLensInputs& physical,
            float manualMultiplier) noexcept;
        // The state bound when no adapted exposure exists (VulkanExposureFeature owns it).
        void setExposureFallback(VkBuffer buffer) noexcept { exposureFallback_ = buffer; }
        // Whether this frame's flare adds anything (the output composites it).
        [[nodiscard]] bool contributes() const noexcept {
            return active() && push_.starburst.z > 0.0f &&
                (push_.lens.z > 0.0f || push_.aperture.w > 0.0f);
        }

        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds& ids) override;
        void registerPasses(VulkanRenderGraphExecutor& graph) override;
        void onGraphReleased() override;
        void destroy() noexcept override;

    private:
        struct Push {
            glm::vec4 target{ 0.0f };      // xy size, zw 1 / size
            glm::vec4 read{ 0.0f };        // xy 1 / read size, z read lod, w mode
            glm::vec4 lens{ 0.0f };        // x aspect, y chain levels, z ghosts, w ghost size
            glm::vec4 aperture{ 0.0f };    // x blades, y curvature, z rotation (rad), w starburst
            glm::vec4 starburst{ 0.0f };   // x length, y level-0 height, z intensity, w threshold
            glm::vec4 exposure{ 1.0f, 0.0f, 0.0f, 0.0f };   // x manual multiplier, y auto
        };
        static_assert(sizeof(Push) == 96);

        static void executeChain(void* owner, VulkanPassContext& context);
        static void executeGather(void* owner, VulkanPassContext& context);
        void createPipeline();
        void destroyPipeline() noexcept;
        void releaseViews() noexcept;

        const VulkanFeatureContext* context_ = nullptr;
        bool enabled_ = false;
        Push push_{};
        VkDescriptorSetLayout descriptorLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
        VkPipeline pipeline_ = VK_NULL_HANDLE;
        VkSampler sampler_ = VK_NULL_HANDLE;
        // Per frame slot: set 0 prefilters the scene into level 0, set i (1..levels-1)
        // downsamples into level i, set `levels` gathers into the flare colour.
        std::array<std::array<VkDescriptorSet, LensFlareMaximumLevels + 1>,
            VulkanFrameScheduler::FramesInFlight> sets_{};
        std::array<std::array<VkImageView, LensFlareMaximumLevels>,
            VulkanFrameScheduler::FramesInFlight> levelViews_{};
        uint32_t levels_ = 0;
        RenderGraph::PassId pass_{};
        RenderGraph::PassId chainPass_{};
        RenderGraph::GraphResourceId scene_{};
        RenderGraph::GraphResourceId chain_{};
        RenderGraph::GraphResourceId flare_{};
        RenderGraph::GraphResourceId exposureState_{};
        VkBuffer exposureFallback_ = VK_NULL_HANDLE;
    };

} // namespace Iridium
