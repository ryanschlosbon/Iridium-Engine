#pragma once

// M8.8 candidate (ADR-0006 decision point 5): the fused visibility-to-
// lighting pass's Vulkan state. visibility_fused_lighting.frag replaces the
// deferred lighting pipeline inside the "lighting" rendering scope, whose
// targets are then scene colour and velocity. Two pipelines of the one
// shader: `fused` writes both (the resolve did not run this frame), the other
// masks velocity and lights from the G-buffer as the deferred pass does.
//
// Sets: 0 view, 1 materials, 2 samplers, 3 the visibility payload (the
// resolve's layout and sets), 4 GPU scene, 5 the lighting set.

#include "VkLightingPipeline.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>

namespace Iridium {

    class VulkanMeshLayouts;
    class VulkanResourceRegistry;

    class VulkanFusedLighting final {
    public:
        VulkanFusedLighting() = default;
        VulkanFusedLighting(const VulkanFusedLighting&) = delete;
        VulkanFusedLighting& operator=(const VulkanFusedLighting&) = delete;
        ~VulkanFusedLighting() = default;

        void init(VkDevice device, VkPipelineCache pipelineCache,
            const VulkanMeshLayouts& layouts, VkDescriptorSetLayout payloadSetLayout,
            VkDescriptorSetLayout lightingSetLayout, VkFormat colorFormat);
        void cleanup() noexcept;
        [[nodiscard]] bool initialized() const noexcept { return layout_ != VK_NULL_HANDLE; }

        struct Sets {
            VkDescriptorSet global = VK_NULL_HANDLE;
            VkDescriptorSet payload = VK_NULL_HANDLE;
            VkDescriptorSet gpuScene = VK_NULL_HANDLE;
            VkDescriptorSet lighting = VK_NULL_HANDLE;
        };
        // Inside the lighting rendering scope: the full-screen draw.
        // `push.debugView.y` is set here from `fused`.
        void record(VkCommandBuffer commandBuffer, uint32_t frame, bool fused,
            const Sets& sets, const VulkanResourceRegistry& resources,
            LightingPushConstants push) const;

    private:
        VkDevice device_ = VK_NULL_HANDLE;
        VkPipelineLayout layout_ = VK_NULL_HANDLE;
        // [0] lights from the G-buffer, velocity masked; [1] fused.
        std::array<VkPipeline, 2> pipelines_{};
    };

} // namespace Iridium
