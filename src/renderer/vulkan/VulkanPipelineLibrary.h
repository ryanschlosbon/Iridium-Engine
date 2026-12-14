#pragma once

#include "renderer/rhi/PipelineTypes.h"
#include "renderer/rhi/ResourcePool.h"
#include "renderer/rhi/GBufferLayout.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>
#include <vulkan/vulkan.h>

namespace Iridium {

    inline constexpr uint32_t VulkanPipelineMaxColorTargets = 6;

    // M7R R4a: a material pipeline target is its attachment formats and
    // pipeline layout; pipelines chain VkPipelineRenderingCreateInfo and are
    // recorded inside the passes' dynamic-rendering scopes.
    struct VulkanPipelineTarget {
        std::array<VkFormat, VulkanPipelineMaxColorTargets> colorFormats{};
        uint32_t colorAttachmentCount = 0;
        VkFormat depthFormat = VK_FORMAT_UNDEFINED;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    };

    struct VulkanPipelineRecord {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipeline gpuSceneIndirectPipeline = VK_NULL_HANDLE;
        // M7.11b: the visibility raster with this record's raster state
        // (cull, winding, depth), opaque and alpha-clipped; only with
        // enableVisibility.
        VkPipeline visibilityPipeline = VK_NULL_HANDLE;
        VkPipeline visibilityMaskedPipeline = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        RenderPassClass renderPass = RenderPassClass::GBuffer;
        // M9.1: forward-opaque pipelines also write velocity (2 targets);
        // compatibility transparency keeps 1. Passes check it before drawing.
        uint32_t colorAttachmentCount = 0;
    };

    struct PipelineStateDescHash {
        std::size_t operator()(const PipelineStateDesc& desc) const noexcept {
            std::size_t seed = 0;
            const auto combine = [&seed](uint32_t value) {
                seed ^= std::hash<uint32_t>{}(value) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
            };

            combine(static_cast<uint32_t>(desc.shaderProgram));
            combine(static_cast<uint32_t>(desc.renderPass));
            combine(static_cast<uint32_t>(desc.topology));
            combine(static_cast<uint32_t>(desc.polygonMode));
            combine(static_cast<uint32_t>(desc.cullMode));
            combine(static_cast<uint32_t>(desc.frontFace));
            combine(static_cast<uint32_t>(desc.blendMode));
            combine(static_cast<uint32_t>(desc.depthCompare));
            combine(desc.colorWriteMask);
            combine(desc.depthTest ? 1u : 0u);
            combine(desc.depthWrite ? 1u : 0u);
            return seed;
        }
    };

    class VulkanPipelineLibrary final {
    public:
        VulkanPipelineLibrary() = default;
        ~VulkanPipelineLibrary() = default;

        VulkanPipelineLibrary(const VulkanPipelineLibrary&) = delete;
        VulkanPipelineLibrary& operator=(const VulkanPipelineLibrary&) = delete;
        VulkanPipelineLibrary(VulkanPipelineLibrary&&) = delete;
        VulkanPipelineLibrary& operator=(VulkanPipelineLibrary&&) = delete;

        void init(VkDevice device, VkPipelineCache pipelineCache,
            VulkanPipelineTarget gBufferTarget,
            VulkanPipelineTarget forwardTarget,
            VulkanPipelineTarget forwardOpaqueTarget,
            VulkanPipelineTarget transparentTarget,
            GBufferLayout gBufferLayout);
        void cleanup() noexcept;

        // M7.11b: G-buffer records created afterwards also get visibility
        // raster pipelines for `target` (the payload plus D32). Before any
        // pipeline is created.
        void enableVisibility(const VulkanPipelineTarget& target);
        PipelineHandle getOrCreatePipeline(const PipelineStateDesc& desc);
        const VulkanPipelineRecord* get(PipelineHandle handle) const noexcept;
        std::size_t pipelineCount() const noexcept { return pipelineMap_.size(); }

    private:
        VkDevice device_ = VK_NULL_HANDLE;
        VkPipelineCache pipelineCache_ = VK_NULL_HANDLE;
        VulkanPipelineTarget gBufferTarget_{};
        VulkanPipelineTarget forwardTarget_{};
        VulkanPipelineTarget forwardOpaqueTarget_{};
        VulkanPipelineTarget transparentTarget_{};
        GBufferLayout gBufferLayout_ = GBufferLayout::CanonicalReference;
        VulkanPipelineTarget visibilityTarget_{};
        ResourcePool<VulkanPipelineRecord, PipelineHandle> pipelineRecords_;
        std::unordered_map<PipelineStateDesc, PipelineHandle, PipelineStateDescHash> pipelineMap_;

        // M9.1: G-buffer and forward-opaque direct draws use the motion
        // vertex variant; transparency uses the plain one.
        VkPipeline createPipeline(const PipelineStateDesc& desc,
            const VulkanPipelineTarget& target,
            const char* vertexShaderPath = nullptr,
            const char* fragmentShaderOverride = nullptr);
        void destroyVisibilityPipelines(VulkanPipelineRecord& record) noexcept;
        VkShaderModule createShaderModule(const std::vector<char>& code) const;
        // A Forward pipeline that writes depth is forward-opaque (velocity).
        [[nodiscard]] static bool writesVelocity(const PipelineStateDesc& desc) noexcept;
        const VulkanPipelineTarget& getTarget(const PipelineStateDesc& desc) const;
    };

} // namespace Iridium
