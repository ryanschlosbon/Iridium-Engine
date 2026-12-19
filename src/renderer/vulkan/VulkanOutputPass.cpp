#include "renderer/vulkan/VulkanOutputPass.h"

#include "renderer/color/AcesOutputLut.h"
#include "renderer/vulkan/VulkanFrameTargets.h"
#include "utils/File.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <string>

namespace Iridium {

    namespace {

        struct OutputPushConstants {
            alignas(16) glm::mat4 inverseViewProjection{ 1.0f };
            alignas(16) glm::vec4 gridPlane{};
            alignas(16) glm::vec4 gridAxisU{};
            alignas(16) glm::vec4 gridSettings{};
            float manualExposureEv = 0.0f;
            float paperWhiteNits = 203.0f;
            float peakNits = 1000.0f;
            uint32_t packedModes = 0;
            // M9.4: x intensity, y 1 = additive (threshold) composite.
            // M9c C3: z 1 / the LUT shaper's log2 span, w the LUT size - 1.
            alignas(16) glm::vec4 bloomLut{};
        };
        // 144 B: the backend requires 144 B of push constants (M9.1).
        static_assert(sizeof(OutputPushConstants) == 144);
        static_assert(offsetof(OutputPushConstants, gridPlane) == 64);
        static_assert(offsetof(OutputPushConstants, manualExposureEv) == 112);

        // M9c C9: the lens variant's push block (output.frag IRIDIUM_LENS), 208 B; its
        // own pipeline layout, so the default keeps 144 B.
        struct OutputLensPushConstants {
            OutputPushConstants base{};
            alignas(16) std::array<float, 4> lensA{};
            alignas(16) std::array<float, 4> lensB{};
            alignas(16) std::array<float, 4> lensC{};
            alignas(16) std::array<float, 4> lensD{};
        };
        static_assert(sizeof(OutputLensPushConstants) == 208);
        static_assert(offsetof(OutputLensPushConstants, lensA) == 144);

        // M9d D2c: display_calibration.frag's push block, within the default layout.
        struct CalibrationPushConstants {
            glm::vec4 levels{};    // background, patch, symbol nits; patch area fraction
            glm::vec4 display{};   // transport, paper white, SDR white, aspect
        };
        static_assert(sizeof(CalibrationPushConstants) <= sizeof(OutputPushConstants));

        [[nodiscard]] VkShaderModule createShaderModule(VkDevice device,
            const std::vector<char>& code) {
            VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
            info.codeSize = code.size();
            info.pCode = reinterpret_cast<const uint32_t*>(code.data());
            VkShaderModule module = VK_NULL_HANDLE;
            if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS) {
                throw std::runtime_error("Failed to create output shader module.");
            }
            return module;
        }

    } // namespace

    VulkanOutputPass::~VulkanOutputPass() {
        cleanup();
    }

    void VulkanOutputPass::init(VkContext& context, VkPipelineCache pipelineCache,
        ::DescriptorAllocator& allocator, VkFormat outputFormat) {
        if (device_ != VK_NULL_HANDLE || outputFormat == VK_FORMAT_UNDEFINED) {
            throw std::logic_error("Output pass initialized incorrectly.");
        }
        device_ = context.getDevice();
        pipelineCache_ = pipelineCache;
        allocator_ = &allocator;

        try {
            // 0 scene, 1 ACES2 LUT, 2 selection mask, 3 depth, 4 velocity (M9.1),
            // 5 exposure state (M9.5, storage buffer), 6 bloom chain (M9.4),
            // 7 volume grade parameters (M9c C5b; the feature binds them per slot),
            // 8 volume grade look LUT (M9c C5c, ColorLut atlas; likewise),
            // 9 lens flare (M9c C9b; the feature binds it per frame while declared).
            std::array<VkDescriptorSetLayoutBinding, 10> bindings{};
            for (uint32_t index = 0; index < bindings.size(); ++index) {
                bindings[index].binding = index;
                bindings[index].descriptorType = index == 5
                    ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                    : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                bindings[index].descriptorCount = 1;
                bindings[index].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            }
            VkDescriptorSetLayoutCreateInfo setInfo{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            setInfo.bindingCount = static_cast<uint32_t>(bindings.size());
            setInfo.pBindings = bindings.data();
            if (vkCreateDescriptorSetLayout(device_, &setInfo, nullptr,
                &descriptorSetLayout_) != VK_SUCCESS) {
                throw std::runtime_error("Failed to create output descriptor layout.");
            }

            const auto createLayout = [&](uint32_t pushBytes, VkPipelineLayout& layout) {
                VkPipelineLayoutCreateInfo layoutInfo{
                    VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
                layoutInfo.setLayoutCount = 1;
                layoutInfo.pSetLayouts = &descriptorSetLayout_;
                const VkPushConstantRange pushConstant{
                    VK_SHADER_STAGE_FRAGMENT_BIT, 0, pushBytes };
                layoutInfo.pushConstantRangeCount = 1;
                layoutInfo.pPushConstantRanges = &pushConstant;
                if (vkCreatePipelineLayout(device_, &layoutInfo, nullptr,
                    &layout) != VK_SUCCESS) {
                    throw std::runtime_error("Failed to create output pipeline layout.");
                }
            };
            createLayout(sizeof(OutputPushConstants), pipelineLayout_);
            createPipeline("assets/shaders/output_frag.spv", pipelineLayout_, outputFormat,
                pipeline_);
            createPipeline("assets/shaders/display_calibration_frag.spv", pipelineLayout_,
                outputFormat, calibrationPipeline_);
            // M9c C9: the lens variant, where the device takes its 208 B push block.
            if (context.getPhysicalDeviceProperties().limits.maxPushConstantsSize >=
                sizeof(OutputLensPushConstants)) {
                createLayout(sizeof(OutputLensPushConstants), lensPipelineLayout_);
                createPipeline("assets/shaders/output_lens_frag.spv", lensPipelineLayout_,
                    outputFormat, lensPipeline_);
            }
        }
        catch (...) {
            cleanup();
            throw;
        }
    }

    void VulkanOutputPass::createPipeline(const char* fragmentPath, VkPipelineLayout layout,
        VkFormat outputFormat, VkPipeline& pipeline) {
        {
            const auto vertexCode = readFile(std::string(PROJECT_ROOT_DIR) +
                "assets/shaders/output_vert.spv");
            const auto fragmentCode = readFile(std::string(PROJECT_ROOT_DIR) + fragmentPath);
            const VkShaderModule vertex = createShaderModule(device_, vertexCode);
            VkShaderModule fragment = VK_NULL_HANDLE;
            try {
                fragment = createShaderModule(device_, fragmentCode);
                VkPipelineShaderStageCreateInfo stages[2]{};
                stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
                stages[0].module = vertex;
                stages[0].pName = "main";
                stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
                stages[1].module = fragment;
                stages[1].pName = "main";
                VkPipelineVertexInputStateCreateInfo vertexInput{
                    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
                VkPipelineInputAssemblyStateCreateInfo assembly{
                    VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
                assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
                VkPipelineViewportStateCreateInfo viewport{
                    VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
                viewport.viewportCount = 1;
                viewport.scissorCount = 1;
                VkPipelineRasterizationStateCreateInfo raster{
                    VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
                raster.polygonMode = VK_POLYGON_MODE_FILL;
                raster.cullMode = VK_CULL_MODE_NONE;
                raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
                raster.lineWidth = 1.0f;
                VkPipelineMultisampleStateCreateInfo multisample{
                    VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
                multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
                VkPipelineColorBlendAttachmentState blend{};
                blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                    VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                    VK_COLOR_COMPONENT_A_BIT;
                VkPipelineColorBlendStateCreateInfo blending{
                    VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
                blending.attachmentCount = 1;
                blending.pAttachments = &blend;
                constexpr std::array dynamicStates{
                    VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
                VkPipelineDynamicStateCreateInfo dynamic{
                    VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
                dynamic.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
                dynamic.pDynamicStates = dynamicStates.data();
                VkGraphicsPipelineCreateInfo pipelineInfo{
                    VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
                pipelineInfo.stageCount = 2;
                pipelineInfo.pStages = stages;
                pipelineInfo.pVertexInputState = &vertexInput;
                pipelineInfo.pInputAssemblyState = &assembly;
                pipelineInfo.pViewportState = &viewport;
                pipelineInfo.pRasterizationState = &raster;
                pipelineInfo.pMultisampleState = &multisample;
                pipelineInfo.pColorBlendState = &blending;
                pipelineInfo.pDynamicState = &dynamic;
                pipelineInfo.layout = layout;
                // R4a: recorded with dynamic rendering into the output target.
                VkPipelineRenderingCreateInfo rendering{
                    VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
                rendering.colorAttachmentCount = 1;
                rendering.pColorAttachmentFormats = &outputFormat;
                pipelineInfo.pNext = &rendering;
                pipelineInfo.renderPass = VK_NULL_HANDLE;
                if (vkCreateGraphicsPipelines(device_, pipelineCache_, 1,
                    &pipelineInfo, nullptr, &pipeline) != VK_SUCCESS) {
                    throw std::runtime_error("Failed to create output pipeline.");
                }
            }
            catch (...) {
                if (fragment != VK_NULL_HANDLE) {
                    vkDestroyShaderModule(device_, fragment, nullptr);
                }
                vkDestroyShaderModule(device_, vertex, nullptr);
                throw;
            }
            vkDestroyShaderModule(device_, fragment, nullptr);
            vkDestroyShaderModule(device_, vertex, nullptr);
        }
    }

    void VulkanOutputPass::rebuildDescriptors(
        const VulkanFrameTargets& frameTargets, VkImageView lutView,
        VkSampler lutSampler) {
        clearDescriptors();
        descriptorSets_.reserve(frameTargets.size());
        try {
            for (size_t index = 0; index < frameTargets.size(); ++index) {
                const VkDescriptorSet set = allocator_->allocate(descriptorSetLayout_);
                descriptorSets_.push_back(set);
                const VkDescriptorImageInfo image{ frameTargets.sampler(),
                    frameTargets.get(index).litScene.view,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                const VkDescriptorImageInfo lut{ lutSampler, lutView,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                const VkDescriptorImageInfo selectionMask{
                    frameTargets.sampler(),
                    frameTargets.get(index).emissive.view,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                const VkDescriptorImageInfo opaqueDepth{
                    frameTargets.sampler(),
                    frameTargets.get(index).depth.view,
                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL };
                const VkDescriptorImageInfo velocity{
                    frameTargets.sampler(),
                    frameTargets.get(index).velocity.view,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                std::array<VkWriteDescriptorSet, 7> writes{};
                writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[0].dstSet = set;
                writes[0].dstBinding = 0;
                writes[0].descriptorCount = 1;
                writes[0].descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[0].pImageInfo = &image;
                writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[1].dstSet = set;
                writes[1].dstBinding = 2;
                writes[1].descriptorCount = 1;
                writes[1].descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[1].pImageInfo = &selectionMask;
                writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[2].dstSet = set;
                writes[2].dstBinding = 3;
                writes[2].descriptorCount = 1;
                writes[2].descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[2].pImageInfo = &opaqueDepth;
                writes[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[3].dstSet = set;
                writes[3].dstBinding = 4;
                writes[3].descriptorCount = 1;
                writes[3].descriptorType =
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[3].pImageInfo = &velocity;
                // M9.4: without bloom binding 6 is never read; the scene
                // colour is a valid image in the declared layout.
                writes[4] = writes[0];
                writes[4].dstBinding = 6;
                // M9c C9b: likewise binding 9 without the lens flare.
                writes[5] = writes[0];
                writes[5].dstBinding = 9;
                uint32_t writeCount = 6;
                if (lutView != VK_NULL_HANDLE && lutSampler != VK_NULL_HANDLE) {
                    writes[6] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                    writes[6].dstSet = set;
                    writes[6].dstBinding = 1;
                    writes[6].descriptorCount = 1;
                    writes[6].descriptorType =
                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    writes[6].pImageInfo = &lut;
                    writeCount = 7;
                }
                vkUpdateDescriptorSets(device_, writeCount, writes.data(), 0, nullptr);
                // M9.5: the fallback until a frame binds its adapted state.
                if (exposureFallback_ != VK_NULL_HANDLE)
                    setExposureBuffer(static_cast<uint32_t>(index), exposureFallback_);
            }
        }
        catch (...) {
            clearDescriptors();
            throw;
        }
    }

    void VulkanOutputPass::clearDescriptors() {
        if (allocator_ != nullptr && !descriptorSets_.empty()) {
            allocator_->free(std::span<const VkDescriptorSet>(descriptorSets_));
        }
        descriptorSets_.clear();
    }

    void VulkanOutputPass::setSceneView(uint32_t frameIndex, VkImageView view,
        VkSampler sampler, uint32_t binding) const {
        if (frameIndex >= descriptorSets_.size()) {
            throw std::out_of_range("Output descriptor frame index is out of range.");
        }
        const VkDescriptorImageInfo image{ sampler, view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        write.dstSet = descriptorSets_[frameIndex];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }

    void VulkanOutputPass::setExposureBuffer(uint32_t frameIndex, VkBuffer buffer) const {
        if (frameIndex >= descriptorSets_.size()) {
            throw std::out_of_range("Output descriptor frame index is out of range.");
        }
        const VkDescriptorBufferInfo state{ buffer, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        write.dstSet = descriptorSets_[frameIndex];
        write.dstBinding = 5;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &state;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }

    void VulkanOutputPass::record(VkCommandBuffer commandBuffer, uint32_t frameIndex,
        VkExtent2D extent,
        float manualExposureEv, uint32_t outputOperator,
        uint32_t outputTransport, float paperWhiteNits,
        float peakNits, bool selectionActive,
        const ViewportGridOverlay& gridOverlay, bool motionVectorView,
        bool autoExposure, const OutputBloom& bloom, const OutputLutShape& lut,
        bool gradeLut, float ditherStrength, uint32_t ditherFrame,
        const Lens::ShaderParameters* lens) const {
        if (frameIndex >= descriptorSets_.size()) {
            throw std::out_of_range("Output descriptor frame index is out of range.");
        }
        // M9c C9: the lens variant only while an effect is active.
        const bool lensActive = lens != nullptr && lens->active && lensPipeline_ != VK_NULL_HANDLE;
        const VkPipelineLayout layout = lensActive ? lensPipelineLayout_ : pipelineLayout_;
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            lensActive ? lensPipeline_ : pipeline_);
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            layout, 0, 1, &descriptorSets_[frameIndex], 0, nullptr);
        OutputLensPushConstants lensPush{};
        OutputPushConstants& push = lensPush.base;
        push.inverseViewProjection = gridOverlay.inverseViewProjection;
        glm::vec3 axisU = gridOverlay.axisU;
        glm::vec3 axisV = gridOverlay.axisV;
        const float axisULength = glm::length(axisU);
        const float axisVLength = glm::length(axisV);
        if (!std::isfinite(axisULength) || axisULength <= 1.0e-6f ||
            !std::isfinite(axisVLength) || axisVLength <= 1.0e-6f) {
            axisU = { 1.0f, 0.0f, 0.0f };
            axisV = { 0.0f, 0.0f, 1.0f };
        }
        else {
            axisU /= axisULength;
            axisV = glm::normalize(axisV - axisU * glm::dot(axisU, axisV));
        }
        const glm::vec3 normal = glm::normalize(glm::cross(axisU, axisV));
        push.gridPlane = glm::vec4(normal,
            -glm::dot(normal, gridOverlay.origin));
        // M9c C6: w = the dither amplitude in 8-bit code steps (0: off).
        push.gridAxisU = glm::vec4(axisU, std::clamp(ditherStrength, 0.0f, 2.0f));
        push.gridSettings = glm::vec4(
            glm::dot(gridOverlay.origin, axisU),
            glm::dot(gridOverlay.origin, axisV),
            (std::max)(gridOverlay.baseSpacingMeters, 1.0e-6f),
            std::clamp(gridOverlay.opacity, 0.0f, 1.0f));
        push.manualExposureEv = manualExposureEv;
        push.paperWhiteNits = paperWhiteNits;
        push.peakNits = peakNits;
        push.packedModes = (outputOperator & 0x3u) |
            ((outputTransport & 0x3u) << 2u) |
            (selectionActive ? 1u << 4u : 0u) |
            (gridOverlay.visible ? 1u << 5u : 0u) |
            (motionVectorView ? 1u << 6u : 0u) |
            (autoExposure ? 1u << 7u : 0u) |
            (bloom.active ? 1u << 8u : 0u) |
            (gradeLut ? 1u << 9u : 0u) |   // M9c C5b
            ((ditherFrame & 0x3Fu) << 10u) |   // M9c C6: the dither pattern's frame
            // M9c C3: the LUT atlas's tiles per row (output.frag lutTileColumns).
            (Color::AcesOutputLut::atlasColumns(lut.size) << 16u);
        push.bloomLut = { bloom.intensity, bloom.additive ? 1.0f : 0.0f, 1.0f / lut.logRange,
            static_cast<float>(lut.size - 1u) };
        if (lensActive) {
            lensPush.lensA = lens->a;
            lensPush.lensB = lens->b;
            lensPush.lensC = lens->c;
            lensPush.lensD = lens->d;
            vkCmdPushConstants(commandBuffer, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                sizeof(lensPush), &lensPush);
        }
        else {
            vkCmdPushConstants(commandBuffer, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                sizeof(push), &push);
        }
        const VkViewport viewport{ 0.0f, 0.0f, static_cast<float>(extent.width),
            static_cast<float>(extent.height), 0.0f, 1.0f };
        const VkRect2D scissor{ { 0, 0 }, extent };
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    }

    void VulkanOutputPass::recordCalibration(VkCommandBuffer commandBuffer,
        VkExtent2D extent, uint32_t transport, float paperWhiteNits,
        const DisplayCalibrationPattern& pattern) const {
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            calibrationPipeline_);
        const auto nits = [](float value) {
            return std::isfinite(value)
                ? std::clamp(value, 0.0f, DisplayCalibrationPattern::MaximumNits) : 0.0f;
        };
        CalibrationPushConstants push{};
        push.levels = { nits(pattern.backgroundNits), nits(pattern.patchNits),
            nits(pattern.symbolNits), std::isfinite(pattern.patchAreaFraction)
                ? std::clamp(pattern.patchAreaFraction, 0.0f, 1.0f) : 0.0f };
        push.display = { static_cast<float>(transport), paperWhiteNits,
            DisplayCalibrationPattern::SdrWhiteNits,
            extent.height > 0 ? static_cast<float>(extent.width) /
                static_cast<float>(extent.height) : 1.0f };
        vkCmdPushConstants(commandBuffer, pipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
            sizeof(push), &push);
        const VkViewport viewport{ 0.0f, 0.0f, static_cast<float>(extent.width),
            static_cast<float>(extent.height), 0.0f, 1.0f };
        const VkRect2D scissor{ { 0, 0 }, extent };
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
        vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    }

    void VulkanOutputPass::cleanup() {
        clearDescriptors();
        if (device_ != VK_NULL_HANDLE) {
            if (pipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device_, pipeline_, nullptr);
            if (calibrationPipeline_ != VK_NULL_HANDLE)
                vkDestroyPipeline(device_, calibrationPipeline_, nullptr);
            if (lensPipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device_, lensPipeline_, nullptr);
            if (pipelineLayout_ != VK_NULL_HANDLE) {
                vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
            }
            if (lensPipelineLayout_ != VK_NULL_HANDLE)
                vkDestroyPipelineLayout(device_, lensPipelineLayout_, nullptr);
            if (descriptorSetLayout_ != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(device_, descriptorSetLayout_, nullptr);
            }
        }
        pipeline_ = VK_NULL_HANDLE;
        calibrationPipeline_ = VK_NULL_HANDLE;
        pipelineLayout_ = VK_NULL_HANDLE;
        lensPipeline_ = VK_NULL_HANDLE;
        lensPipelineLayout_ = VK_NULL_HANDLE;
        descriptorSetLayout_ = VK_NULL_HANDLE;
        allocator_ = nullptr;
        device_ = VK_NULL_HANDLE;
    }

} // namespace Iridium
