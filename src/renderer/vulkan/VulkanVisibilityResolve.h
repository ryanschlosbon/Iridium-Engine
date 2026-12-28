#pragma once

// M7.11b: the visibility resolve's Vulkan state. A full-screen fragment pass
// (visibility_resolve.frag) inside the "gbuffer" rendering scope reads the
// visibility payload and writes the six G-buffer attachments; depth stays
// the visibility raster's (bound, neither tested nor written). Owns the
// payload's descriptor set layout (set 3), the pipeline layout (global,
// material, sampler, payload, GPU scene), the pipeline for the active
// G-buffer layout, a nearest sampler and one payload set per frame slot.

#include "renderer/rhi/GBufferLayout.h"

#include "VulkanFrameScheduler.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>

class DescriptorAllocator;

namespace Iridium {

    class VulkanMeshLayouts;
    class VulkanResourceRegistry;

    class VulkanVisibilityResolve final {
    public:
        static constexpr uint32_t FrameCount = VulkanFrameScheduler::FramesInFlight;

        VulkanVisibilityResolve() = default;
        VulkanVisibilityResolve(const VulkanVisibilityResolve&) = delete;
        VulkanVisibilityResolve& operator=(const VulkanVisibilityResolve&) = delete;
        ~VulkanVisibilityResolve() = default;

        void init(VkDevice device, VkPipelineCache pipelineCache,
            ::DescriptorAllocator& descriptors, const VulkanMeshLayouts& layouts,
            GBufferLayout gBufferLayout);
        void cleanup() noexcept;
        [[nodiscard]] bool initialized() const noexcept { return pipeline_ != VK_NULL_HANDLE; }

        // Inside the G-buffer rendering scope, viewport and scissor set: binds
        // the frame slot's payload set (rewritten when the graph's payload
        // view changed; the slot's previous submission has completed) and
        // draws the full-screen triangle.
        void record(VkCommandBuffer commandBuffer, uint32_t frame,
            VkImageView payloadView, VkDescriptorSet globalSet,
            VkDescriptorSet gpuSceneSet, const VulkanResourceRegistry& resources);
        // M8.8: the payload set (set 3) for another reader of the payload
        // (the fused lighting candidate): its layout, and the frame slot's
        // set, rewritten when the graph's payload view changed.
        [[nodiscard]] VkDescriptorSetLayout payloadSetLayout() const noexcept {
            return payloadSetLayout_;
        }
        [[nodiscard]] VkDescriptorSet payloadSet(uint32_t frame, VkImageView payloadView);

    private:
        [[nodiscard]] VkShaderModule createShaderModule(const char* relativePath) const;
        void createPipeline(GBufferLayout gBufferLayout);

        VkDevice device_ = VK_NULL_HANDLE;
        VkPipelineCache pipelineCache_ = VK_NULL_HANDLE;
        VkDescriptorSetLayout payloadSetLayout_ = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
        VkPipeline pipeline_ = VK_NULL_HANDLE;
        VkSampler sampler_ = VK_NULL_HANDLE;
        std::array<VkDescriptorSet, FrameCount> payloadSets_{};
        std::array<VkImageView, FrameCount> boundViews_{};
    };

} // namespace Iridium
