#include "renderer/vulkan/VulkanDepthOfFieldFeature.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VkContext.h"
#include "renderer/vulkan/VulkanFrameTargets.h"
#include "renderer/vulkan/VulkanFrameTelemetry.h"
#include "renderer/vulkan/VulkanMeshLayouts.h"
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

    struct DepthOfFieldPushConstants {
        glm::vec4 extent{ 0.0f };    // xy size, zw 1 / size
        glm::vec4 lens{ 0.0f };      // x radius scale (px), y focus (m), z max radius, w shape area
        glm::vec4 shape{ 0.0f };     // x blades, y curvature, z rotation (rad), w rings
        glm::uvec4 control{ 0u };    // x mode, y tile size, zw tiles
    };
    static_assert(sizeof(DepthOfFieldPushConstants) == 64);

    constexpr uint32_t ModeCocTiles = 0;
    constexpr uint32_t ModePrefilter = 1;
    constexpr uint32_t ModeNeighborMax = 2;
    constexpr uint32_t GroupSize = 16;
    constexpr uint32_t SetupBindings = 7;    // 2 sampled, 5 storage
    // 0-4 sampled inputs, 5 the storage output, 6 sampled: the half-resolution result
    // (C8c composite; a sampled input stands in for the other variants).
    constexpr uint32_t GatherBindings = 7;
    constexpr uint32_t GatherStorageBinding = 5;
    constexpr float Pi = 3.14159265358979f;

    void requireSuccess(VkResult result, const char* operation) {
        if (result != VK_SUCCESS)
            throw std::runtime_error(std::string(operation) +
                " failed with VkResult " + std::to_string(static_cast<int>(result)));
    }

    VkDescriptorType setupType(uint32_t binding) {
        return binding < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                           : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }

    VkDescriptorType gatherType(uint32_t binding) {
        return binding == GatherStorageBinding ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                               : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    }

    VkDescriptorSetLayout createSetLayout(VkDevice device, uint32_t count,
        VkDescriptorType (*type)(uint32_t), const char* name) {
        std::vector<VkDescriptorSetLayoutBinding> bindings(count);
        for (uint32_t binding = 0; binding < count; ++binding)
            bindings[binding] = { binding, type(binding), 1, VK_SHADER_STAGE_COMPUTE_BIT,
                nullptr };
        VkDescriptorSetLayoutCreateInfo info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        info.bindingCount = count;
        info.pBindings = bindings.data();
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        requireSuccess(vkCreateDescriptorSetLayout(device, &info, nullptr, &layout), name);
        return layout;
    }

    VkPipeline createComputePipeline(const VulkanFeatureContext& context,
        VkPipelineLayout layout, const char* spirv, const char* name) {
        const std::vector<char> code = readFile(std::string(PROJECT_ROOT_DIR) + spirv);
        VkShaderModuleCreateInfo shaderInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        shaderInfo.codeSize = code.size();
        shaderInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule shader = VK_NULL_HANDLE;
        requireSuccess(vkCreateShaderModule(context.device, &shaderInfo, nullptr, &shader), name);
        const VkPipelineShaderStageCreateInfo stage{
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr };
        const VkComputePipelineCreateInfo pipelineInfo{
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
            stage, layout, VK_NULL_HANDLE, -1 };
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkResult result = vkCreateComputePipelines(context.device, context.pipelineCache,
            1, &pipelineInfo, nullptr, &pipeline);
        vkDestroyShaderModule(context.device, shader, nullptr);
        requireSuccess(result, name);
        return pipeline;
    }

} // namespace

uint32_t VulkanDepthOfFieldFeature::tileSize() const noexcept {
    return std::clamp(settings_.maxRadiusPixels, 8u, 128u);
}

float VulkanDepthOfFieldFeature::apertureArea(int32_t blades, float curvature) noexcept {
    if (blades < 3) return Pi;
    // Area = integral of r(theta)^2 / 2 over the turn, with the shader's radius function
    // (polygon of circumradius 1 rounded toward the circle by the curvature).
    constexpr int Steps = 4096;
    const float sector = 2.0f * Pi / static_cast<float>(blades);
    const float c = std::clamp(curvature, 0.0f, 1.0f);
    double area = 0.0;
    for (int i = 0; i < Steps; ++i) {
        const float a = (static_cast<float>(i) + 0.5f) * (2.0f * Pi / Steps);
        const float t = a - sector * std::floor(a / sector) - 0.5f * sector;
        const float r = std::cos(0.5f * sector) / std::cos(t) * (1.0f - c) + c;
        area += 0.5 * static_cast<double>(r) * r;
    }
    return static_cast<float>(area * (2.0 * Pi / Steps));
}

void VulkanDepthOfFieldFeature::stageFrame(const PhysicalDepthOfFieldInputs& physical,
    const glm::mat4& projection, uint32_t temporalIndex, VkDescriptorSet globalSet) noexcept {
    globalSet_ = globalSet;
    temporalIndex_ = temporalIndex;
    lens_ = physical;
    projectionScale_ = std::abs(projection[1][1]);
    const int32_t blades = physical.apertureBlades < 3 ? 0 : physical.apertureBlades;
    const float curvature = std::clamp(physical.bladeCurvature, 0.0f, 1.0f);
    if (blades != areaBlades_ || curvature != areaCurvature_) {
        areaBlades_ = blades;
        areaCurvature_ = curvature;
        apertureArea_ = apertureArea(blades, curvature);
    }
}

void VulkanDepthOfFieldFeature::create(const VulkanFeatureContext& context) {
    context_ = &context;
}

void VulkanDepthOfFieldFeature::createPipelines() {
    const VkDevice device = context_->device;
    try {
        setupLayout_ = createSetLayout(device, SetupBindings, &setupType,
            "vkCreateDescriptorSetLayout(depth of field setup)");
        gatherLayout_ = createSetLayout(device, GatherBindings, &gatherType,
            "vkCreateDescriptorSetLayout(depth of field gather)");
        const VkPushConstantRange push{ VK_SHADER_STAGE_COMPUTE_BIT, 0,
            sizeof(DepthOfFieldPushConstants) };
        const std::array setupSets{ context_->meshLayouts.getGlobalSetLayout(), setupLayout_ };
        VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layoutInfo.setLayoutCount = static_cast<uint32_t>(setupSets.size());
        layoutInfo.pSetLayouts = setupSets.data();
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &push;
        requireSuccess(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &setupPipelineLayout_),
            "vkCreatePipelineLayout(depth of field setup)");
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &gatherLayout_;
        requireSuccess(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &gatherPipelineLayout_),
            "vkCreatePipelineLayout(depth of field gather)");
        setupPipeline_ = createComputePipeline(*context_, setupPipelineLayout_,
            "assets/shaders/depth_of_field_setup_comp.spv",
            "vkCreateComputePipelines(depth of field setup)");
        gatherPipeline_ = createComputePipeline(*context_, gatherPipelineLayout_,
            "assets/shaders/depth_of_field_gather_comp.spv",
            "vkCreateComputePipelines(depth of field gather)");
        gatherHalfPipeline_ = createComputePipeline(*context_, gatherPipelineLayout_,
            "assets/shaders/depth_of_field_gather_half_comp.spv",
            "vkCreateComputePipelines(depth of field gather, half resolution)");
        gatherCompositePipeline_ = createComputePipeline(*context_, gatherPipelineLayout_,
            "assets/shaders/depth_of_field_gather_composite_comp.spv",
            "vkCreateComputePipelines(depth of field gather, composite)");

        VkSamplerCreateInfo sampler{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        requireSuccess(vkCreateSampler(device, &sampler, nullptr, &pointSampler_),
            "vkCreateSampler(depth of field)");
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        requireSuccess(vkCreateSampler(device, &sampler, nullptr, &linearSampler_),
            "vkCreateSampler(depth of field, linear)");
        for (VkDescriptorSet& set : setupSets_) set = context_->descriptors.allocate(setupLayout_);
        for (VkDescriptorSet& set : gatherSets_) set = context_->descriptors.allocate(gatherLayout_);
        for (VkDescriptorSet& set : gatherHalfSets_)
            set = context_->descriptors.allocate(gatherLayout_);
    }
    catch (...) {
        destroyPipelines();
        throw;
    }
}

void VulkanDepthOfFieldFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
    setupPass_ = ids.depthOfFieldSetup;
    gatherPass_ = ids.depthOfFieldGather;
    gatherHalfPass_ = ids.depthOfFieldGatherHalf;
    halfDefocused_ = ids.depthOfFieldHalfDefocused;
    sceneColor_ = ids.depthOfFieldInput;
    depth_ = ids.depth;
    coc_ = ids.depthOfFieldCoc;
    halfColor_ = ids.depthOfFieldHalfColor;
    quarterColor_ = ids.depthOfFieldQuarterColor;
    tileMax_ = ids.depthOfFieldTileMax;
    neighborMax_ = ids.depthOfFieldNeighborMax;
    defocused_ = ids.depthOfFieldColor;
    // C8b: before TAA (the input is scene.color, not the resolve) the pattern varies.
    temporalNoise_ = ids.taaResolve.isValid() && ids.depthOfFieldInput.isValid() &&
        ids.depthOfFieldInput != ids.resolvedSceneColor;
    if (gatherPass_.isValid() && setupPipeline_ == VK_NULL_HANDLE) createPipelines();
}

void VulkanDepthOfFieldFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
    if (!gatherPass_.isValid()) return;
    graph.registerPass(setupPass_, { this, nullptr, &executeSetup,
        "gpu.post.depth_of_field_setup", GpuRangePlacement::AfterBarriers, false });
    if (gatherHalfPass_.isValid())
        graph.registerPass(gatherHalfPass_, { this, nullptr, &executeGatherHalf,
            "gpu.post.depth_of_field_gather_half", GpuRangePlacement::AfterBarriers, false });
    graph.registerPass(gatherPass_, { this, nullptr, &executeGather,
        "gpu.post.depth_of_field_gather", GpuRangePlacement::AfterBarriers, false });
}

void VulkanDepthOfFieldFeature::onGraphReleased() {
    setupPass_ = {};
    gatherPass_ = {};
    gatherHalfPass_ = {};
}

namespace {

    // The push constants of both passes for this frame's lens and extent.
    DepthOfFieldPushConstants lensConstants(const DepthOfFieldSettings& settings,
        const PhysicalDepthOfFieldInputs& lens, float projectionScale, float apertureArea,
        VkExtent2D extent, uint32_t tile, VkExtent2D tiles) {
        DepthOfFieldPushConstants push{};
        const float width = static_cast<float>(extent.width);
        const float height = static_cast<float>(extent.height);
        push.extent = { width, height, 1.0f / width, 1.0f / height };
        float scale = 0.0f;
        float focus = 1.0f;
        if (lens.active && projectionScale > 0.0f) {
            // Thin lens: the focal length that gives the projection's vertical field of
            // view on the sensor; radius = A f / (2 (s - f)) x H / h at infinity, A = f / N.
            const float sensor = (std::max)(lens.sensorHeightMm, 1.0f) * 1.0e-3f;
            const float focal = 0.5f * sensor * projectionScale;
            const float fNumber = std::clamp(lens.fNumber, 0.5f, 64.0f);
            focus = (std::max)(lens.focusDistanceMeters, focal * 1.001f + 1.0e-4f);
            scale = 0.5f * (focal * focal / fNumber) / (focus - focal) * (height / sensor) *
                std::clamp(lens.strength, 0.0f, 2.0f) * std::clamp(settings.strength, 0.0f, 2.0f);
        }
        push.lens = { scale, focus, static_cast<float>(tile), apertureArea };
        const int32_t blades = lens.apertureBlades < 3 ? 0 : lens.apertureBlades;
        push.shape = { static_cast<float>(blades), std::clamp(lens.bladeCurvature, 0.0f, 1.0f),
            lens.bladeRotationDegrees * (Pi / 180.0f),
            static_cast<float>(std::clamp(settings.rings, 2u, 16u)) };
        push.control = { 0u, tile, tiles.width, tiles.height };
        return push;
    }

} // namespace

void VulkanDepthOfFieldFeature::executeSetup(void* owner, VulkanPassContext& context) {
    auto& self = *static_cast<VulkanDepthOfFieldFeature*>(owner);
    const uint32_t frame = context.frame.frameIndex;
    VulkanRenderGraphExecutor& graph = context.graph;
    // The resolved colour may be a TAA history slot (parity, view set): this slot's
    // set is rewritten each frame (not in flight).
    const VkDescriptorImageInfo images[SetupBindings]{
        { self.linearSampler_, graph.image(frame, self.sceneColor_).view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { self.pointSampler_, graph.image(frame, self.depth_).view,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL },
        { VK_NULL_HANDLE, graph.image(frame, self.coc_).view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, graph.image(frame, self.halfColor_).view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, graph.image(frame, self.quarterColor_).view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, graph.image(frame, self.tileMax_).view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, graph.image(frame, self.neighborMax_).view, VK_IMAGE_LAYOUT_GENERAL },
    };
    std::array<VkWriteDescriptorSet, SetupBindings> writes{};
    for (uint32_t binding = 0; binding < SetupBindings; ++binding)
        writes[binding] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
            self.setupSets_[frame], binding, 0, 1, setupType(binding),
            &images[binding], nullptr, nullptr };
    vkUpdateDescriptorSets(self.context_->device, static_cast<uint32_t>(writes.size()),
        writes.data(), 0, nullptr);

    const VkExtent2D extent = self.context_->frameTargets.extent();
    const uint32_t tile = self.tileSize();
    const VkExtent2D tiles = graph.image(frame, self.tileMax_).extent;
    DepthOfFieldPushConstants push = lensConstants(self.settings_, self.lens_,
        self.projectionScale_, self.apertureArea_, extent, tile, tiles);

    const VkCommandBuffer cmd = context.commandBuffer;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.setupPipeline_);
    const std::array sets{ self.globalSet_, self.setupSets_[frame] };
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.setupPipelineLayout_, 0,
        static_cast<uint32_t>(sets.size()), sets.data(), 0, nullptr);
    VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    const auto dispatch = [&](uint32_t mode, uint32_t x, uint32_t y) {
        push.control.x = mode;
        vkCmdPushConstants(cmd, self.setupPipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
            sizeof(push), &push);
        vkCmdDispatch(cmd, x, y, 1);
    };
    // One workgroup per tile; the prefilter needs no tile result, so it runs before the
    // barrier the neighbour max waits on.
    dispatch(ModeCocTiles, tiles.width, tiles.height);
    const VkExtent2D half{ (extent.width + 1u) / 2u, (extent.height + 1u) / 2u };
    dispatch(ModePrefilter, (half.width + GroupSize - 1) / GroupSize,
        (half.height + GroupSize - 1) / GroupSize);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    dispatch(ModeNeighborMax, (tiles.width + GroupSize - 1) / GroupSize,
        (tiles.height + GroupSize - 1) / GroupSize);
    VulkanFrameTelemetry& telemetry = self.context_->telemetry;
    if (telemetry.collecting()) telemetry.counters().dispatchRecorded += 3;
}

void VulkanDepthOfFieldFeature::executeGather(void* owner, VulkanPassContext& context) {
    static_cast<VulkanDepthOfFieldFeature*>(owner)->recordGather(context, false);
}

void VulkanDepthOfFieldFeature::executeGatherHalf(void* owner, VulkanPassContext& context) {
    static_cast<VulkanDepthOfFieldFeature*>(owner)->recordGather(context, true);
}

void VulkanDepthOfFieldFeature::recordGather(VulkanPassContext& context, bool half) {
    const uint32_t frame = context.frame.frameIndex;
    VulkanRenderGraphExecutor& graph = context.graph;
    const bool optimized = gatherHalfPass_.isValid();
    // The half pass reads no full-resolution colour and writes the half result; the
    // composite gather samples it. Unused bindings take an image the pass already reads.
    const VkImageView halfColor = graph.image(frame, halfColor_).view;
    const VkImageView input = half ? halfColor : graph.image(frame, sceneColor_).view;
    const VkImageView output = graph.image(frame, half ? halfDefocused_ : defocused_).view;
    const VkImageView halfResult = optimized && !half
        ? graph.image(frame, halfDefocused_).view : halfColor;
    const VkDescriptorImageInfo images[GatherBindings]{
        { linearSampler_, input, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { pointSampler_, graph.image(frame, coc_).view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { linearSampler_, halfColor, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { linearSampler_, graph.image(frame, quarterColor_).view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { pointSampler_, graph.image(frame, neighborMax_).view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { VK_NULL_HANDLE, output, VK_IMAGE_LAYOUT_GENERAL },
        { pointSampler_, halfResult, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    const VkDescriptorSet set = half ? gatherHalfSets_[frame] : gatherSets_[frame];
    std::array<VkWriteDescriptorSet, GatherBindings> writes{};
    for (uint32_t binding = 0; binding < GatherBindings; ++binding)
        writes[binding] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, binding, 0, 1,
            gatherType(binding), &images[binding], nullptr, nullptr };
    vkUpdateDescriptorSets(context_->device, static_cast<uint32_t>(writes.size()),
        writes.data(), 0, nullptr);

    const VkExtent2D extent = context_->frameTargets.extent();
    const uint32_t tile = tileSize();
    const VkExtent2D tiles = graph.image(frame, neighborMax_).extent;
    DepthOfFieldPushConstants push = lensConstants(settings_, lens_, projectionScale_,
        apertureArea_, extent, tile, tiles);
    if (temporalNoise_) push.control.x = 1u | (temporalIndex_ << 1u);
    const VkCommandBuffer cmd = context.commandBuffer;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
        half ? gatherHalfPipeline_ : optimized ? gatherCompositePipeline_ : gatherPipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gatherPipelineLayout_, 0, 1,
        &set, 0, nullptr);
    vkCmdPushConstants(cmd, gatherPipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
        sizeof(push), &push);
    const VkExtent2D grid = half
        ? VkExtent2D{ (extent.width + 1u) / 2u, (extent.height + 1u) / 2u } : extent;
    vkCmdDispatch(cmd, (grid.width + GroupSize - 1) / GroupSize,
        (grid.height + GroupSize - 1) / GroupSize, 1);
    VulkanFrameTelemetry& telemetry = context_->telemetry;
    if (telemetry.collecting()) telemetry.counters().dispatchRecorded += 1;
}

void VulkanDepthOfFieldFeature::destroyPipelines() noexcept {
    if (context_ == nullptr) return;
    const VkDevice device = context_->device;
    for (auto* sets : { &setupSets_, &gatherSets_, &gatherHalfSets_ })
        for (VkDescriptorSet& set : *sets) {
            if (set != VK_NULL_HANDLE) context_->descriptors.free(std::span(&set, 1));
            set = VK_NULL_HANDLE;
        }
    for (VkPipeline* pipeline : { &setupPipeline_, &gatherPipeline_, &gatherHalfPipeline_,
             &gatherCompositePipeline_ }) {
        if (*pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, *pipeline, nullptr);
        *pipeline = VK_NULL_HANDLE;
    }
    for (VkPipelineLayout* layout : { &setupPipelineLayout_, &gatherPipelineLayout_ }) {
        if (*layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, *layout, nullptr);
        *layout = VK_NULL_HANDLE;
    }
    for (VkDescriptorSetLayout* layout : { &setupLayout_, &gatherLayout_ }) {
        if (*layout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, *layout, nullptr);
        *layout = VK_NULL_HANDLE;
    }
    for (VkSampler* sampler : { &pointSampler_, &linearSampler_ }) {
        if (*sampler != VK_NULL_HANDLE) vkDestroySampler(device, *sampler, nullptr);
        *sampler = VK_NULL_HANDLE;
    }
}

void VulkanDepthOfFieldFeature::destroy() noexcept {
    destroyPipelines();
    setupPass_ = {};
    gatherPass_ = {};
    gatherHalfPass_ = {};
    context_ = nullptr;
}

} // namespace Iridium
