#include "renderer/vulkan/VulkanMotionBlurFeature.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VkContext.h"
#include "renderer/vulkan/VulkanFrameTargets.h"
#include "renderer/vulkan/VulkanFrameTelemetry.h"
#include "renderer/vulkan/VulkanMeshLayouts.h"
#include "renderer/vulkan/VulkanProductionGraphIds.h"
#include "utils/File.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace Iridium {
namespace {

    struct MotionBlurPushConstants {
        glm::vec4 extent{ 0.0f };    // xy size, zw 1 / size
        glm::vec4 blur{ 0.0f };      // x shutter x strength / 2, y max radius, z samples
        glm::uvec4 control{ 0u };    // x mode, y tile size, zw tiles
        glm::uvec4 options{ 0u };    // x: bit 0 uniform fast path, bit 1 taps by blur length
    };
    static_assert(sizeof(MotionBlurPushConstants) == 64);

    constexpr uint32_t ModeTileMax = 0;
    constexpr uint32_t ModeNeighborMax = 1;
    constexpr uint32_t ModeGather = 2;
    constexpr uint32_t GroupSize = 16;

    void requireSuccess(VkResult result, const char* operation) {
        if (result != VK_SUCCESS)
            throw std::runtime_error(std::string(operation) +
                " failed with VkResult " + std::to_string(static_cast<int>(result)));
    }

} // namespace

uint32_t VulkanMotionBlurFeature::tileSize() const noexcept {
    return std::clamp(settings_.maxRadiusPixels, 8u, 128u);
}

void VulkanMotionBlurFeature::stageFrame(const PhysicalMotionBlurInputs& physical,
    float viewDeltaSeconds, VkDescriptorSet globalSet) noexcept {
    globalSet_ = globalSet;
    float fraction = std::clamp(settings_.shutterAngleDegrees, 0.0f, 360.0f) / 360.0f;
    // The physical shutter relative to this view's frame time (a first turn has no
    // frame time: the shutter angle stands in).
    if (physical.active && viewDeltaSeconds > 0.0f)
        fraction = std::clamp(physical.shutterSeconds / viewDeltaSeconds, 0.0f, 4.0f) *
            std::clamp(physical.strength, 0.0f, 2.0f);
    shutter_ = fraction * std::clamp(settings_.strength, 0.0f, 2.0f);
}

void VulkanMotionBlurFeature::create(const VulkanFeatureContext& context) {
    context_ = &context;
}

void VulkanMotionBlurFeature::createPipeline() {
    const VkDevice device = context_->device;
    try {
        std::array<VkDescriptorSetLayoutBinding, 7> bindings{};
        for (uint32_t binding = 0; binding < bindings.size(); ++binding)
            bindings[binding] = { binding, binding < 3
                ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
        VkDescriptorSetLayoutCreateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        setInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        setInfo.pBindings = bindings.data();
        requireSuccess(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &descriptorLayout_),
            "vkCreateDescriptorSetLayout(motion blur)");
        const std::array layouts{ context_->meshLayouts.getGlobalSetLayout(), descriptorLayout_ };
        const VkPushConstantRange push{ VK_SHADER_STAGE_COMPUTE_BIT, 0,
            sizeof(MotionBlurPushConstants) };
        VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layoutInfo.setLayoutCount = static_cast<uint32_t>(layouts.size());
        layoutInfo.pSetLayouts = layouts.data();
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &push;
        requireSuccess(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout_),
            "vkCreatePipelineLayout(motion blur)");

        const std::vector<char> code = readFile(std::string(PROJECT_ROOT_DIR) +
            "assets/shaders/motion_blur_comp.spv");
        VkShaderModuleCreateInfo shaderInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        shaderInfo.codeSize = code.size();
        shaderInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule shader = VK_NULL_HANDLE;
        requireSuccess(vkCreateShaderModule(device, &shaderInfo, nullptr, &shader),
            "vkCreateShaderModule(motion blur)");
        const VkPipelineShaderStageCreateInfo stage{
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr };
        const VkComputePipelineCreateInfo pipelineInfo{
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
            stage, pipelineLayout_, VK_NULL_HANDLE, -1 };
        const VkResult result = vkCreateComputePipelines(device, context_->pipelineCache, 1,
            &pipelineInfo, nullptr, &pipeline_);
        vkDestroyShaderModule(device, shader, nullptr);
        requireSuccess(result, "vkCreateComputePipelines(motion blur)");

        VkSamplerCreateInfo sampler{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        requireSuccess(vkCreateSampler(device, &sampler, nullptr, &pointSampler_),
            "vkCreateSampler(motion blur)");
        // C7b: the colour taps average their stretch of the motion line through the
        // anisotropic footprint (one pixel wide, a tap spacing long; the scene colour
        // has one level, so this is a line of bilinear probes on it). C7c: the
        // footprint is capped at 4 probes (Full: the same scores as 16 at about 20%
        // less cost) or 2 (Optimized).
        const float deviceLimit =
            context_->vk.getPhysicalDeviceProperties().limits.maxSamplerAnisotropy;
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        sampler.anisotropyEnable = VK_TRUE;
        sampler.maxAnisotropy = (std::min)(4.0f, deviceLimit);
        requireSuccess(vkCreateSampler(device, &sampler, nullptr, &linearSampler_),
            "vkCreateSampler(motion blur, linear)");
        sampler.maxAnisotropy = (std::min)(2.0f, deviceLimit);
        requireSuccess(vkCreateSampler(device, &sampler, nullptr, &optimizedSampler_),
            "vkCreateSampler(motion blur, optimized)");
        for (VkDescriptorSet& set : sets_) set = context_->descriptors.allocate(descriptorLayout_);
    }
    catch (...) {
        destroyPipeline();
        throw;
    }
}

void VulkanMotionBlurFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
    pass_ = ids.motionBlur;
    sceneColor_ = ids.motionBlurInput;
    // Before TAA (D-C7a) the sampling noise varies per frame, for TAA to integrate.
    temporalNoise_ = ids.motionBlurColor.isValid() && ids.temporalInput == ids.motionBlurColor;
    depth_ = ids.depth;
    velocity_ = ids.gbufferVelocity;
    tileMax_ = ids.motionBlurTileMax;
    neighborMax_ = ids.motionBlurNeighborMax;
    packed_ = ids.motionBlurPacked;
    blurred_ = ids.motionBlurColor;
    if (pass_.isValid() && pipeline_ == VK_NULL_HANDLE) createPipeline();
}

void VulkanMotionBlurFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
    if (!pass_.isValid()) return;
    graph.registerPass(pass_, { this, nullptr, &execute, "gpu.post.motion_blur",
        GpuRangePlacement::AfterBarriers, false });
}

void VulkanMotionBlurFeature::onGraphReleased() {
    pass_ = {};
}

void VulkanMotionBlurFeature::execute(void* owner, VulkanPassContext& context) {
    auto& self = *static_cast<VulkanMotionBlurFeature*>(owner);
    const uint32_t frame = context.frame.frameIndex;
    VulkanRenderGraphExecutor& graph = context.graph;
    // The resolved colour may be a TAA history slot (parity, view set): this slot's
    // set is rewritten each frame (not in flight).
    const VkDescriptorImageInfo images[7]{
        { self.settings_.quality == MotionBlurQuality::Optimized ? self.optimizedSampler_
            : self.linearSampler_, graph.image(frame, self.sceneColor_).view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { self.pointSampler_, graph.image(frame, self.depth_).view,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL },
        { self.pointSampler_, graph.image(frame, self.velocity_).view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { VK_NULL_HANDLE, graph.image(frame, self.tileMax_).view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, graph.image(frame, self.neighborMax_).view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, graph.image(frame, self.blurred_).view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, graph.image(frame, self.packed_).view, VK_IMAGE_LAYOUT_GENERAL },
    };
    std::array<VkWriteDescriptorSet, 7> writes{};
    for (uint32_t binding = 0; binding < 7; ++binding)
        writes[binding] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, self.sets_[frame],
            binding, 0, 1, binding < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &images[binding], nullptr, nullptr };
    vkUpdateDescriptorSets(self.context_->device, static_cast<uint32_t>(writes.size()),
        writes.data(), 0, nullptr);

    const VkExtent2D extent = self.context_->frameTargets.extent();
    const uint32_t tile = self.tileSize();
    const VkExtent2D tiles = graph.image(frame, self.tileMax_).extent;
    MotionBlurPushConstants push{};
    push.extent = { static_cast<float>(extent.width), static_cast<float>(extent.height),
        1.0f / static_cast<float>(extent.width), 1.0f / static_cast<float>(extent.height) };
    push.blur = { 0.5f * self.shutter_, static_cast<float>(tile),
        static_cast<float>(std::clamp(self.settings_.samples, 4u, 64u)),
        self.temporalNoise_ ? 1.0f : 0.0f };
    push.control = { ModeTileMax, tile, tiles.width, tiles.height };
    // C7c: the optimised quality takes the uniform-neighbourhood fast path and sets the
    // tap count by blur length.
    if (self.settings_.quality == MotionBlurQuality::Optimized) push.options.x = 3u;

    const VkCommandBuffer cmd = context.commandBuffer;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipeline_);
    const std::array sets{ self.globalSet_, self.sets_[frame] };
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelineLayout_, 0,
        static_cast<uint32_t>(sets.size()), sets.data(), 0, nullptr);
    VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    const auto dispatch = [&](uint32_t mode, uint32_t x, uint32_t y, bool last) {
        push.control.x = mode;
        vkCmdPushConstants(cmd, self.pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
            sizeof(push), &push);
        vkCmdDispatch(cmd, x, y, 1);
        if (!last)
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    };
    // One workgroup per tile; then one thread per tile; then one per pixel.
    dispatch(ModeTileMax, tiles.width, tiles.height, false);
    dispatch(ModeNeighborMax, (tiles.width + GroupSize - 1) / GroupSize,
        (tiles.height + GroupSize - 1) / GroupSize, false);
    dispatch(ModeGather, (extent.width + GroupSize - 1) / GroupSize,
        (extent.height + GroupSize - 1) / GroupSize, true);
    VulkanFrameTelemetry& telemetry = self.context_->telemetry;
    if (telemetry.collecting()) telemetry.counters().dispatchRecorded += 3;
}

void VulkanMotionBlurFeature::destroyPipeline() noexcept {
    if (context_ == nullptr) return;
    const VkDevice device = context_->device;
    for (VkDescriptorSet& set : sets_) {
        if (set != VK_NULL_HANDLE) context_->descriptors.free(std::span(&set, 1));
        set = VK_NULL_HANDLE;
    }
    if (pipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline_, nullptr);
    if (pipelineLayout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, pipelineLayout_, nullptr);
    if (descriptorLayout_ != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, descriptorLayout_, nullptr);
    if (pointSampler_ != VK_NULL_HANDLE) vkDestroySampler(device, pointSampler_, nullptr);
    if (linearSampler_ != VK_NULL_HANDLE) vkDestroySampler(device, linearSampler_, nullptr);
    if (optimizedSampler_ != VK_NULL_HANDLE) vkDestroySampler(device, optimizedSampler_, nullptr);
    linearSampler_ = VK_NULL_HANDLE;
    optimizedSampler_ = VK_NULL_HANDLE;
    pipeline_ = VK_NULL_HANDLE;
    pipelineLayout_ = VK_NULL_HANDLE;
    descriptorLayout_ = VK_NULL_HANDLE;
    pointSampler_ = VK_NULL_HANDLE;
}

void VulkanMotionBlurFeature::destroy() noexcept {
    destroyPipeline();
    pass_ = {};
    context_ = nullptr;
}

} // namespace Iridium
