#include "renderer/vulkan/VulkanVisibilityResolve.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VulkanGBufferLayout.h"
#include "renderer/vulkan/VulkanMeshLayouts.h"
#include "renderer/vulkan/VulkanResourceRegistry.h"
#include "utils/File.h"

#include <array>
#include <stdexcept>
#include <string>
#include <vector>

namespace Iridium {
namespace {

    void requireSuccess(VkResult result, const char* operation) {
        if (result != VK_SUCCESS)
            throw std::runtime_error(std::string(operation) + " failed");
    }

} // namespace

    void VulkanVisibilityResolve::init(VkDevice device, VkPipelineCache pipelineCache,
        ::DescriptorAllocator& descriptors, const VulkanMeshLayouts& layouts,
        GBufferLayout gBufferLayout) {
        if (device_ != VK_NULL_HANDLE)
            throw std::logic_error("VulkanVisibilityResolve was initialized more than once");
        device_ = device;
        pipelineCache_ = pipelineCache;
        try {
            VkDescriptorSetLayoutBinding payload{};
            payload.binding = 0u;
            payload.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            payload.descriptorCount = 1u;
            payload.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            VkDescriptorSetLayoutCreateInfo setInfo{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            setInfo.bindingCount = 1u;
            setInfo.pBindings = &payload;
            requireSuccess(vkCreateDescriptorSetLayout(device_, &setInfo, nullptr,
                &payloadSetLayout_), "vkCreateDescriptorSetLayout(visibility payload)");

            const std::array<VkDescriptorSetLayout, 5> setLayouts{
                layouts.getGlobalSetLayout(), layouts.getMaterialSetLayout(),
                layouts.getSamplerSetLayout(), payloadSetLayout_,
                layouts.getGpuSceneSetLayout() };
            VkPipelineLayoutCreateInfo layoutInfo{
                VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
            layoutInfo.pSetLayouts = setLayouts.data();
            requireSuccess(vkCreatePipelineLayout(device_, &layoutInfo, nullptr,
                &pipelineLayout_), "vkCreatePipelineLayout(visibility resolve)");

            VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
            samplerInfo.magFilter = VK_FILTER_NEAREST;
            samplerInfo.minFilter = VK_FILTER_NEAREST;
            samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            samplerInfo.maxLod = 0.0f;
            requireSuccess(vkCreateSampler(device_, &samplerInfo, nullptr, &sampler_),
                "vkCreateSampler(visibility payload)");

            for (VkDescriptorSet& set : payloadSets_)
                set = descriptors.allocate(payloadSetLayout_);
            boundViews_.fill(VK_NULL_HANDLE);
            createPipeline(gBufferLayout);
        }
        catch (...) {
            cleanup();
            throw;
        }
    }

    void VulkanVisibilityResolve::cleanup() noexcept {
        if (device_ == VK_NULL_HANDLE) return;
        // The payload sets return with their pool (the backend's allocator).
        if (pipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device_, pipeline_, nullptr);
        if (pipelineLayout_ != VK_NULL_HANDLE)
            vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (payloadSetLayout_ != VK_NULL_HANDLE)
            vkDestroyDescriptorSetLayout(device_, payloadSetLayout_, nullptr);
        if (sampler_ != VK_NULL_HANDLE) vkDestroySampler(device_, sampler_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
        pipelineLayout_ = VK_NULL_HANDLE;
        payloadSetLayout_ = VK_NULL_HANDLE;
        sampler_ = VK_NULL_HANDLE;
        payloadSets_.fill(VK_NULL_HANDLE);
        boundViews_.fill(VK_NULL_HANDLE);
        device_ = VK_NULL_HANDLE;
    }

    void VulkanVisibilityResolve::record(VkCommandBuffer commandBuffer, uint32_t frame,
        VkImageView payloadView, VkDescriptorSet globalSet, VkDescriptorSet gpuSceneSet,
        const VulkanResourceRegistry& resources) {
        const VkDescriptorSet payload = payloadSet(frame, payloadView);
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            pipelineLayout_, 0u, 1u, &globalSet, 0u, nullptr);
        resources.bindMaterialDescriptors(commandBuffer, frame, pipelineLayout_);
        const std::array<VkDescriptorSet, 2> sceneSets{ payload, gpuSceneSet };
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            pipelineLayout_, 3u, static_cast<uint32_t>(sceneSets.size()),
            sceneSets.data(), 0u, nullptr);
        vkCmdDraw(commandBuffer, 3u, 1u, 0u, 0u);
    }

    VkDescriptorSet VulkanVisibilityResolve::payloadSet(uint32_t frame,
        VkImageView payloadView) {
        if (pipeline_ == VK_NULL_HANDLE || frame >= FrameCount ||
            payloadView == VK_NULL_HANDLE)
            throw std::logic_error("Visibility resolve recorded without its state");
        if (boundViews_[frame] != payloadView) {
            const VkDescriptorImageInfo image{ sampler_, payloadView,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            write.dstSet = payloadSets_[frame];
            write.dstBinding = 0u;
            write.descriptorCount = 1u;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &image;
            vkUpdateDescriptorSets(device_, 1u, &write, 0u, nullptr);
            boundViews_[frame] = payloadView;
        }
        return payloadSets_[frame];
    }

    void VulkanVisibilityResolve::createPipeline(GBufferLayout gBufferLayout) {
        VkShaderModule vertex = VK_NULL_HANDLE;
        VkShaderModule fragment = VK_NULL_HANDLE;
        try {
            vertex = createShaderModule("assets/shaders/lighting_vert.spv");
            fragment = createShaderModule(
                gBufferLayout == GBufferLayout::CanonicalReference
                    ? "assets/shaders/visibility_resolve_frag.spv"
                    : "assets/shaders/visibility_resolve_packed_frag.spv");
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
            depthStencil.depthTestEnable = VK_FALSE;
            depthStencil.depthWriteEnable = VK_FALSE;
            const auto formats = vulkanGBufferPassColorAttachmentFormats(gBufferLayout);
            std::array<VkPipelineColorBlendAttachmentState,
                VulkanGBufferPassColorAttachmentCount> blends{};
            for (VkPipelineColorBlendAttachmentState& blend : blends) {
                blend.blendEnable = VK_FALSE;
                blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                    VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                    VK_COLOR_COMPONENT_A_BIT;
            }
            VkPipelineColorBlendStateCreateInfo colorBlend{
                VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            colorBlend.attachmentCount = static_cast<uint32_t>(blends.size());
            colorBlend.pAttachments = blends.data();
            VkPipelineRenderingCreateInfo rendering{
                VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
            rendering.colorAttachmentCount = static_cast<uint32_t>(formats.size());
            rendering.pColorAttachmentFormats = formats.data();
            rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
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
            pipelineInfo.layout = pipelineLayout_;
            requireSuccess(vkCreateGraphicsPipelines(device_, pipelineCache_, 1u,
                &pipelineInfo, nullptr, &pipeline_),
                "vkCreateGraphicsPipelines(visibility resolve)");
            vkDestroyShaderModule(device_, fragment, nullptr);
            vkDestroyShaderModule(device_, vertex, nullptr);
        }
        catch (...) {
            if (fragment != VK_NULL_HANDLE) vkDestroyShaderModule(device_, fragment, nullptr);
            if (vertex != VK_NULL_HANDLE) vkDestroyShaderModule(device_, vertex, nullptr);
            throw;
        }
    }

    VkShaderModule VulkanVisibilityResolve::createShaderModule(
        const char* relativePath) const {
        const std::vector<char> code = readFile(std::string(PROJECT_ROOT_DIR) + relativePath);
        VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        info.codeSize = code.size();
        info.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        requireSuccess(vkCreateShaderModule(device_, &info, nullptr, &module),
            "vkCreateShaderModule(visibility resolve)");
        return module;
    }

} // namespace Iridium
