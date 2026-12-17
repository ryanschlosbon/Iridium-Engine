#include "renderer/vulkan/VulkanLensFlareFeature.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VkContext.h"
#include "renderer/vulkan/VulkanFrameTargets.h"
#include "renderer/vulkan/VulkanFrameTelemetry.h"
#include "renderer/vulkan/VulkanProductionGraphIds.h"
#include "utils/File.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace Iridium {
namespace {

    constexpr uint32_t GroupSize = 8;
    // lens_flare.comp modes.
    constexpr float ModePrefilter = 0.0f;
    constexpr float ModeDownsample = 1.0f;
    constexpr float ModeGather = 2.0f;
    // The starburst's share of the light above the threshold at strength 1 (its spikes
    // together; the ghosts' shares are in the shader), and its length at 1 as a fraction of
    // the frame height.
    constexpr float StarburstShare = 2.0e-2f;
    constexpr float StarburstLength = 0.25f;

    void requireSuccess(VkResult result, const char* operation) {
        if (result != VK_SUCCESS)
            throw std::runtime_error(std::string(operation) +
                " failed with VkResult " + std::to_string(static_cast<int>(result)));
    }

    VkExtent2D levelExtent(VkExtent2D base, uint32_t level) noexcept {
        return { (std::max)(base.width >> level, 1u), (std::max)(base.height >> level, 1u) };
    }

} // namespace

void VulkanLensFlareFeature::create(const VulkanFeatureContext& context) {
    context_ = &context;
}

void VulkanLensFlareFeature::stageFrame(const LensEffectsSettings& effective,
    const PhysicalLensInputs& physical, float manualMultiplier) noexcept {
    const float intensity = std::clamp(effective.flareIntensity, 0.0f, 4.0f);
    const int32_t blades = physical.aperture ? physical.apertureBlades : effective.flareBlades;
    const float curvature = physical.aperture ? std::clamp(physical.bladeCurvature, 0.0f, 1.0f) : 0.0f;
    const float rotation = (physical.aperture ? physical.bladeRotationDegrees
        : effective.flareBladeRotationDegrees) * (3.14159265358979f / 180.0f);
    // Rounded blades diffract less along their normals.
    const float straightness = (1.0f - curvature) * (1.0f - curvature);
    push_.lens.z = static_cast<float>((std::min)(effective.flareGhosts, 8u));
    push_.lens.w = std::clamp(effective.flareGhostSize, 0.25f, 4.0f);
    push_.aperture = { static_cast<float>(std::clamp(blades, 0, 16)), curvature, rotation,
        StarburstShare * std::clamp(effective.flareStarburst, 0.0f, 4.0f) * straightness * intensity };
    push_.starburst.x = StarburstLength * std::clamp(effective.flareStarburstLength, 0.25f, 4.0f);
    push_.starburst.z = intensity;
    push_.starburst.w = std::clamp(effective.flareThreshold, 0.0f, 64.0f);
    push_.exposure.x = manualMultiplier;
}

void VulkanLensFlareFeature::createPipeline() {
    const VkDevice device = context_->device;
    try {
        const std::array bindings{
            VkDescriptorSetLayoutBinding{ 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            VkDescriptorSetLayoutBinding{ 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            // The adapted exposure state (the prefilter's threshold; Auto mode).
            VkDescriptorSetLayoutBinding{ 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo setInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        setInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        setInfo.pBindings = bindings.data();
        requireSuccess(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &descriptorLayout_),
            "vkCreateDescriptorSetLayout(lens flare)");
        const VkPushConstantRange push{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push) };
        VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &descriptorLayout_;
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &push;
        requireSuccess(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout_),
            "vkCreatePipelineLayout(lens flare)");
        const std::vector<char> code = readFile(std::string(PROJECT_ROOT_DIR) +
            "assets/shaders/lens_flare_comp.spv");
        VkShaderModuleCreateInfo shaderInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        shaderInfo.codeSize = code.size();
        shaderInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule shader = VK_NULL_HANDLE;
        requireSuccess(vkCreateShaderModule(device, &shaderInfo, nullptr, &shader),
            "vkCreateShaderModule(lens flare)");
        const VkPipelineShaderStageCreateInfo stage{
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr };
        const VkComputePipelineCreateInfo pipelineInfo{
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
            stage, pipelineLayout_, VK_NULL_HANDLE, -1 };
        const VkResult result = vkCreateComputePipelines(device, context_->pipelineCache, 1,
            &pipelineInfo, nullptr, &pipeline_);
        vkDestroyShaderModule(device, shader, nullptr);
        requireSuccess(result, "vkCreateComputePipelines(lens flare)");
        // Bilinear within a level; the level is chosen explicitly (lod).
        VkSamplerCreateInfo sampler{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler.maxLod = VK_LOD_CLAMP_NONE;
        requireSuccess(vkCreateSampler(device, &sampler, nullptr, &sampler_),
            "vkCreateSampler(lens flare)");
        for (auto& frame : sets_)
            for (VkDescriptorSet& set : frame) set = context_->descriptors.allocate(descriptorLayout_);
    }
    catch (...) {
        destroyPipeline();
        throw;
    }
}

void VulkanLensFlareFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
    // A rebuild follows device idle; views of the previous plan are unused.
    releaseViews();
    pass_ = ids.lensFlare;
    chainPass_ = ids.lensFlareChainPass;
    scene_ = ids.postSceneColor;
    chain_ = ids.lensFlareChain;
    flare_ = ids.lensFlareColor;
    exposureState_ = ids.exposureCurrent;
    levels_ = 0;
    if (!pass_.isValid()) return;
    if (pipeline_ == VK_NULL_HANDLE) createPipeline();

    const VkDevice device = context_->device;
    for (uint32_t frame = 0; frame < VulkanFrameScheduler::FramesInFlight; ++frame) {
        const VulkanImageResource& chain = context_->graph.image(frame, chain_);
        const VulkanImageResource& flare = context_->graph.image(frame, flare_);
        if (chain.mipLevels == 0 || chain.mipLevels > LensFlareMaximumLevels)
            throw std::logic_error("The lens flare chain's level count is invalid");
        levels_ = chain.mipLevels;
        std::array<VkImageView, LensFlareMaximumLevels>& views = levelViews_[frame];
        for (uint32_t level = 0; level < levels_; ++level) {
            VkImageViewCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            info.image = chain.image;
            info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            info.format = chain.format;
            info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1 };
            requireSuccess(vkCreateImageView(device, &info, nullptr, &views[level]),
                "vkCreateImageView(lens flare level)");
        }
        // Set 0's scene source (binding 0) and exposure (binding 2) are written per
        // frame; the downsamples read the chain (whole view, explicit lod) in GENERAL inside
        // the chain pass, the gather after it, sampled. Binding 2 holds the fallback (only
        // the prefilter reads it).
        const VkDescriptorImageInfo chainSource{ sampler_, chain.view, VK_IMAGE_LAYOUT_GENERAL };
        const VkDescriptorImageInfo chainSampled{ sampler_, chain.view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        const VkDescriptorBufferInfo fallback{ exposureFallback_, 0, VK_WHOLE_SIZE };
        std::array<VkDescriptorImageInfo, LensFlareMaximumLevels + 1> targets{};
        std::array<VkWriteDescriptorSet, 3 * (LensFlareMaximumLevels + 1)> writes{};
        uint32_t count = 0;
        for (uint32_t index = 0; index <= levels_; ++index) {
            const VkDescriptorSet set = sets_[frame][index];
            writes[count++] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &fallback, nullptr };
            targets[index] = { VK_NULL_HANDLE,
                index == levels_ ? flare.view : views[index], VK_IMAGE_LAYOUT_GENERAL };
            writes[count++] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &targets[index], nullptr, nullptr };
            if (index != 0)
                writes[count++] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1,
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    index == levels_ ? &chainSampled : &chainSource, nullptr, nullptr };
        }
        vkUpdateDescriptorSets(device, count, writes.data(), 0, nullptr);
    }
}

void VulkanLensFlareFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
    if (!pass_.isValid()) return;
    graph.registerPass(chainPass_, { this, nullptr, &executeChain, "gpu.post.lens_flare_chain",
        GpuRangePlacement::AfterBarriers, false });
    graph.registerPass(pass_, { this, nullptr, &executeGather, "gpu.post.lens_flare",
        GpuRangePlacement::AfterBarriers, false });
}

void VulkanLensFlareFeature::onGraphReleased() {
    releaseViews();
    pass_ = chainPass_ = {};
    scene_ = chain_ = flare_ = exposureState_ = {};
    levels_ = 0;
}

void VulkanLensFlareFeature::releaseViews() noexcept {
    if (context_ == nullptr) return;
    for (auto& frame : levelViews_) {
        for (VkImageView& view : frame) {
            if (view != VK_NULL_HANDLE) vkDestroyImageView(context_->device, view, nullptr);
            view = VK_NULL_HANDLE;
        }
    }
}

void VulkanLensFlareFeature::executeChain(void* owner, VulkanPassContext& context) {
    auto& self = *static_cast<VulkanLensFlareFeature*>(owner);
    const uint32_t frame = context.frame.frameIndex;
    VulkanRenderGraphExecutor& graph = context.graph;
    const auto& sets = self.sets_[frame];
    // The post colour may be a TAA history slot (parity, view set); this slot's set is
    // not in flight.
    const VkDescriptorImageInfo scene{ self.sampler_, graph.image(frame, self.scene_).view,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const bool autoExposure = self.exposureState_.isValid();
    const VkDescriptorBufferInfo exposure{ autoExposure
        ? graph.buffer(frame, self.exposureState_).buffer : self.exposureFallback_,
        0, VK_WHOLE_SIZE };
    const VkWriteDescriptorSet writes[2]{
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[0], 0, 0, 1,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &scene, nullptr, nullptr },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[0], 2, 0, 1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &exposure, nullptr },
    };
    vkUpdateDescriptorSets(self.context_->device, 2, writes, 0, nullptr);

    const VkExtent2D sceneExtent = self.context_->frameTargets.extent();
    const VkExtent2D chainExtent = graph.image(frame, self.chain_).extent;
    const uint32_t levels = self.levels_;
    const VkCommandBuffer cmd = context.commandBuffer;
    // Each level is read by the next dispatch.
    VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    Push push = self.push_;
    push.exposure.y = autoExposure ? 1.0f : 0.0f;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipeline_);
    for (uint32_t level = 0; level < levels; ++level) {
        const VkExtent2D destination = levelExtent(chainExtent, level);
        const VkExtent2D read = level == 0 ? sceneExtent : levelExtent(chainExtent, level - 1);
        push.target = { static_cast<float>(destination.width),
            static_cast<float>(destination.height), 1.0f / static_cast<float>(destination.width),
            1.0f / static_cast<float>(destination.height) };
        push.read = { 1.0f / static_cast<float>(read.width), 1.0f / static_cast<float>(read.height),
            level == 0 ? 0.0f : static_cast<float>(level - 1),
            level == 0 ? ModePrefilter : ModeDownsample };
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelineLayout_,
            0, 1, &sets[level], 0, nullptr);
        vkCmdPushConstants(cmd, self.pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
            sizeof(push), &push);
        vkCmdDispatch(cmd, (destination.width + GroupSize - 1) / GroupSize,
            (destination.height + GroupSize - 1) / GroupSize, 1);
        if (level + 1 < levels)
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    VulkanFrameTelemetry& telemetry = self.context_->telemetry;
    if (telemetry.collecting()) telemetry.counters().dispatchRecorded += levels;
}

void VulkanLensFlareFeature::executeGather(void* owner, VulkanPassContext& context) {
    auto& self = *static_cast<VulkanLensFlareFeature*>(owner);
    const uint32_t frame = context.frame.frameIndex;
    VulkanRenderGraphExecutor& graph = context.graph;
    const VkExtent2D chainExtent = graph.image(frame, self.chain_).extent;
    const VkExtent2D destination = graph.image(frame, self.flare_).extent;
    const VkCommandBuffer cmd = context.commandBuffer;
    Push push = self.push_;
    push.target = { static_cast<float>(destination.width), static_cast<float>(destination.height),
        1.0f / static_cast<float>(destination.width), 1.0f / static_cast<float>(destination.height) };
    push.read = { 1.0f / static_cast<float>(chainExtent.width),
        1.0f / static_cast<float>(chainExtent.height), 0.0f, ModeGather };
    push.lens.x = static_cast<float>(chainExtent.width) / static_cast<float>(chainExtent.height);
    push.lens.y = static_cast<float>(self.levels_);
    push.starburst.y = static_cast<float>(chainExtent.height);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelineLayout_,
        0, 1, &self.sets_[frame][self.levels_], 0, nullptr);
    vkCmdPushConstants(cmd, self.pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
        sizeof(push), &push);
    vkCmdDispatch(cmd, (destination.width + GroupSize - 1) / GroupSize,
        (destination.height + GroupSize - 1) / GroupSize, 1);
    VulkanFrameTelemetry& telemetry = self.context_->telemetry;
    if (telemetry.collecting()) telemetry.counters().dispatchRecorded += 1;
}

void VulkanLensFlareFeature::destroyPipeline() noexcept {
    if (context_ == nullptr) return;
    const VkDevice device = context_->device;
    for (auto& frame : sets_) {
        for (VkDescriptorSet& set : frame) {
            if (set != VK_NULL_HANDLE) context_->descriptors.free(std::span(&set, 1));
            set = VK_NULL_HANDLE;
        }
    }
    if (pipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline_, nullptr);
    if (pipelineLayout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, pipelineLayout_, nullptr);
    if (descriptorLayout_ != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, descriptorLayout_, nullptr);
    if (sampler_ != VK_NULL_HANDLE) vkDestroySampler(device, sampler_, nullptr);
    pipeline_ = VK_NULL_HANDLE;
    pipelineLayout_ = VK_NULL_HANDLE;
    descriptorLayout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
}

void VulkanLensFlareFeature::destroy() noexcept {
    releaseViews();
    destroyPipeline();
    pass_ = {};
    levels_ = 0;
    context_ = nullptr;
}

} // namespace Iridium
