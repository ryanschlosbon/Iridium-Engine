#include "renderer/vulkan/VulkanFusedLighting.h"

#include "renderer/vulkan/VulkanGBufferLayout.h"
#include "renderer/vulkan/VulkanMeshLayouts.h"
#include "renderer/vulkan/VulkanResourceRegistry.h"
#include "utils/File.h"

#include <stdexcept>
#include <string>
#include <vector>

namespace Iridium {
namespace {

    void requireSuccess(VkResult result, const char* operation) {
        if (result != VK_SUCCESS)
            throw std::runtime_error(std::string(operation) + " failed");
    }

    VkShaderModule loadModule(VkDevice device, const char* relativePath) {
        const std::vector<char> code = readFile(std::string(PROJECT_ROOT_DIR) + relativePath);
        VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        info.codeSize = code.size();
        info.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        requireSuccess(vkCreateShaderModule(device, &info, nullptr, &module),
            "vkCreateShaderModule(fused lighting)");
        return module;
    }

} // namespace

    void VulkanFusedLighting::init(VkDevice device, VkPipelineCache pipelineCache,
        const VulkanMeshLayouts& layouts, VkDescriptorSetLayout payloadSetLayout,
        VkDescriptorSetLayout lightingSetLayout, VkFormat colorFormat) {
        if (device_ != VK_NULL_HANDLE)
            throw std::logic_error("VulkanFusedLighting was initialized more than once");
        device_ = device;
        VkShaderModule vertex = VK_NULL_HANDLE;
        VkShaderModule fragment = VK_NULL_HANDLE;
        try {
            const std::array<VkDescriptorSetLayout, 6> setLayouts{
                layouts.getGlobalSetLayout(), layouts.getMaterialSetLayout(),
                layouts.getSamplerSetLayout(), payloadSetLayout,
                layouts.getGpuSceneSetLayout(), lightingSetLayout };
            const VkPushConstantRange push{ VK_SHADER_STAGE_FRAGMENT_BIT, 0u,
                sizeof(LightingPushConstants) };
            VkPipelineLayoutCreateInfo layoutInfo{
                VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
            layoutInfo.pSetLayouts = setLayouts.data();
            layoutInfo.pushConstantRangeCount = 1u;
            layoutInfo.pPushConstantRanges = &push;
            requireSuccess(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &layout_),
                "vkCreatePipelineLayout(fused lighting)");

            vertex = loadModule(device_, "assets/shaders/lighting_vert.spv");
            fragment = loadModule(device_, "assets/shaders/visibility_fused_lighting_frag.spv");
            const std::array<VkPipelineShaderStageCreateInfo, 2> stages{{
                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                    VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr },
                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                    VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr },
            }};
            VkPipelineVertexInputStateCreateInfo vertexInput{
                VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
            VkPipelineInputAssemblyStateCreateInfo inputAssembly{
                VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
            inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            const std::array<VkDynamicState, 2> dynamicStates{
                VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
            VkPipelineDynamicStateCreateInfo dynamicState{
                VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            dynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
            dynamicState.pDynamicStates = dynamicStates.data();
            VkPipelineViewportStateCreateInfo viewportState{
                VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
            viewportState.viewportCount = 1u;
            viewportState.scissorCount = 1u;
            VkPipelineRasterizationStateCreateInfo rasterizer{
                VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
            rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
            rasterizer.cullMode = VK_CULL_MODE_NONE;
            rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;
            rasterizer.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo multisampling{
                VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo depthStencil{
                VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
            const std::array<VkFormat, 2> formats{ colorFormat, VulkanVelocityFormat };
            VkPipelineRenderingCreateInfo rendering{
                VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
            rendering.colorAttachmentCount = static_cast<uint32_t>(formats.size());
            rendering.pColorAttachmentFormats = formats.data();
            for (uint32_t fused = 0; fused < pipelines_.size(); ++fused) {
                std::array<VkPipelineColorBlendAttachmentState, 2> blends{};
                blends[0].colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                    VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                    VK_COLOR_COMPONENT_A_BIT;
                // Velocity only on a fused frame; otherwise the G-buffer
                // pass's values stay.
                blends[1].colorWriteMask = fused != 0u
                    ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT : 0u;
                VkPipelineColorBlendStateCreateInfo colorBlend{
                    VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
                colorBlend.attachmentCount = static_cast<uint32_t>(blends.size());
                colorBlend.pAttachments = blends.data();
                VkGraphicsPipelineCreateInfo pipelineInfo{
                    VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
                pipelineInfo.pNext = &rendering;
                pipelineInfo.stageCount = static_cast<uint32_t>(stages.size());
                pipelineInfo.pStages = stages.data();
                pipelineInfo.pVertexInputState = &vertexInput;
                pipelineInfo.pInputAssemblyState = &inputAssembly;
                pipelineInfo.pViewportState = &viewportState;
                pipelineInfo.pRasterizationState = &rasterizer;
                pipelineInfo.pMultisampleState = &multisampling;
                pipelineInfo.pDepthStencilState = &depthStencil;
                pipelineInfo.pColorBlendState = &colorBlend;
                pipelineInfo.pDynamicState = &dynamicState;
                pipelineInfo.layout = layout_;
                requireSuccess(vkCreateGraphicsPipelines(device_, pipelineCache, 1u,
                    &pipelineInfo, nullptr, &pipelines_[fused]),
                    "vkCreateGraphicsPipelines(fused lighting)");
            }
            vkDestroyShaderModule(device_, fragment, nullptr);
            vkDestroyShaderModule(device_, vertex, nullptr);
        }
        catch (...) {
            if (fragment != VK_NULL_HANDLE) vkDestroyShaderModule(device_, fragment, nullptr);
            if (vertex != VK_NULL_HANDLE) vkDestroyShaderModule(device_, vertex, nullptr);
            cleanup();
            throw;
        }
    }

    void VulkanFusedLighting::cleanup() noexcept {
        if (device_ == VK_NULL_HANDLE) return;
        for (VkPipeline& pipeline : pipelines_) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device_, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        if (layout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, layout_, nullptr);
        layout_ = VK_NULL_HANDLE;
        device_ = VK_NULL_HANDLE;
    }

    void VulkanFusedLighting::record(VkCommandBuffer commandBuffer, uint32_t frame,
        bool fused, const Sets& sets, const VulkanResourceRegistry& resources,
        LightingPushConstants push) const {
        if (layout_ == VK_NULL_HANDLE)
            throw std::logic_error("Fused lighting recorded without its state");
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            pipelines_[fused ? 1u : 0u]);
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_,
            0u, 1u, &sets.global, 0u, nullptr);
        resources.bindMaterialDescriptors(commandBuffer, frame, layout_);
        const std::array<VkDescriptorSet, 3> rest{ sets.payload, sets.gpuScene,
            sets.lighting };
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_,
            3u, static_cast<uint32_t>(rest.size()), rest.data(), 0u, nullptr);
        push.debugView.y = fused ? 1 : 0;
        vkCmdPushConstants(commandBuffer, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0u,
            sizeof(push), &push);
        vkCmdDraw(commandBuffer, 3u, 1u, 0u, 0u);
    }

} // namespace Iridium
