#include "renderer/vulkan/VulkanClusterGeometryFeature.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VkContext.h"
#include "renderer/vulkan/VulkanClusterGeometryShared.h"
#include "renderer/vulkan/VulkanGpuSceneState.h"
#include "renderer/vulkan/VulkanMeshLayouts.h"
#include "renderer/vulkan/VulkanRenderGraphExecutor.h"
#include "renderer/vulkan/VulkanResourceRegistry.h"
#include "utils/File.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

// M8: the cluster geometry feature's resources and lifetime.

namespace Iridium {

    using namespace ClusterGeometryDetail;

    VkShaderModule VulkanClusterGeometryFeature::loadShader(const char* path) const {
        const auto code = readFile(std::string(PROJECT_ROOT_DIR) + path);
        VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        info.codeSize = code.size();
        info.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        require(vkCreateShaderModule(context_->device, &info, nullptr, &module),
            "shader module creation failed");
        return module;
    }

    VkPipeline VulkanClusterGeometryFeature::createComputePipeline(const char* path,
        VkPipelineLayout layout) const {
        const VkShaderModule shader = loadShader(path);
        VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr };
        info.layout = layout;
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkResult result = vkCreateComputePipelines(context_->device,
            context_->pipelineCache, 1, &info, nullptr, &pipeline);
        vkDestroyShaderModule(context_->device, shader, nullptr);
        require(result, "compute pipeline creation failed");
        return pipeline;
    }

    VkPipeline VulkanClusterGeometryFeature::createMeshPipeline(VkShaderModule first,
        VkShaderModule fragment, bool twoSided, VkShaderStageFlagBits firstStage) const {
        const std::array stages{
            VkPipelineShaderStageCreateInfo{
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                firstStage, first, "main", nullptr },
            VkPipelineShaderStageCreateInfo{
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr },
        };
        VkPipelineViewportStateCreateInfo viewport{
            VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        // As the indexed visibility pipelines (ModelRuntimeProduct's default
        // raster state): clockwise front faces, back faces culled unless the
        // material is two-sided, depth test Less with writes.
        VkPipelineRasterizationStateCreateInfo raster{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = twoSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
        raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth{
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        depth.depthTestEnable = VK_TRUE;
        depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        blend.attachmentCount = 1;
        blend.pAttachments = &attachment;
        const std::array dynamicStates{ VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamic{
            VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dynamic.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
        dynamic.pDynamicStates = dynamicStates.data();
        const VkFormat payloadFormat = VK_FORMAT_R32G32B32A32_UINT;
        VkPipelineRenderingCreateInfo rendering{
            VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &payloadFormat;
        rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

        VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        info.pNext = &rendering;
        info.stageCount = static_cast<uint32_t>(stages.size());
        info.pStages = stages.data();
        // A vertex-stage pipeline (the merge's full-screen triangle) has no
        // vertex buffers; mesh pipelines ignore both states.
        VkPipelineVertexInputStateCreateInfo vertexInput{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo assembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        if (firstStage == VK_SHADER_STAGE_VERTEX_BIT) {
            info.pVertexInputState = &vertexInput;
            info.pInputAssemblyState = &assembly;
        }
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = layout_;
        VkPipeline pipeline = VK_NULL_HANDLE;
        require(vkCreateGraphicsPipelines(context_->device, context_->pipelineCache, 1,
            &info, nullptr, &pipeline), "mesh pipeline creation failed");
        return pipeline;
    }

    void VulkanClusterGeometryFeature::create(const VulkanFeatureContext& context) {
        context_ = &context;
        if (!settings_.enabled) return;
        if (!context.vk.hasMeshShader() || !context.vk.hasBufferDeviceAddress() ||
            !context.vk.hasFragmentShaderBarycentric()) {
            if (!settings_.clusters) {
                // Only the indexed culler's occlusion asked for the feature.
                std::cout << "--indexed-occlusion needs VK_EXT_mesh_shader, buffer device "
                    "addresses and VK_KHR_fragment_shader_barycentric; it is off" << std::endl;
                settings_.enabled = false;
                return;
            }
            if (!settings_.required) {
                // --geometry-path auto: clustered models draw through indexed,
                // and the application does not load their cluster data
                // (RenderBackendCapabilities::virtualizedGeometry).
                std::cout << "Virtualized geometry is unavailable on this device (it "
                    "needs VK_EXT_mesh_shader, buffer device addresses and "
                    "VK_KHR_fragment_shader_barycentric): clustered models draw "
                    "through the indexed path" << std::endl;
                settings_.enabled = false;
                return;
            }
            throw std::runtime_error("--geometry-path virtualized requires "
                "VK_EXT_mesh_shader, buffer device addresses and "
                "VK_KHR_fragment_shader_barycentric");
        }
        settings_.visibleCapacity = (std::min)(settings_.visibleCapacity,
            context.vk.maxMeshWorkGroupCount());
        drawMeshTasksIndirect_ = reinterpret_cast<decltype(drawMeshTasksIndirect_)>(
            vkGetDeviceProcAddr(context.device, "vkCmdDrawMeshTasksIndirectEXT"));
        if (drawMeshTasksIndirect_ == nullptr || settings_.visibleCapacity == 0)
            throw std::runtime_error("Virtualized geometry: mesh draw entry point missing");

        // M8.6: the hybrid needs 64-bit atomics on a storage buffer; without
        // them every cluster stays on the mesh path.
        softwareActive_ = settings_.clusters && settings_.softwareRaster &&
            context.vk.hasInt64Atomics() && context.vk.hasFragmentStores();
        if (settings_.clusters && settings_.softwareRaster && !softwareActive_) {
            std::cout << "Virtualized geometry: the hybrid rasterizer needs shaderInt64, "
                "shaderBufferInt64Atomics and fragmentStoresAndAtomics; using mesh "
                "shaders only" << std::endl;
        }
        softwareCapacity_ = softwareActive_
            ? (std::min)(settings_.softwareCapacity, 1u << 20u) : 1u;

        std::array<VkDescriptorSetLayoutBinding, 10> bindings{};
        for (uint32_t binding = 0; binding < bindings.size(); ++binding) {
            bindings[binding] = { binding, binding == 3u
                    ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                    : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                1u, kFeatureStages, nullptr };
        }
        VkDescriptorSetLayoutCreateInfo setInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        setInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        setInfo.pBindings = bindings.data();
        require(vkCreateDescriptorSetLayout(context.device, &setInfo, nullptr, &setLayout_),
            "set layout creation failed");
        VkDescriptorSetLayoutCreateInfo emptyInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        require(vkCreateDescriptorSetLayout(context.device, &emptyInfo, nullptr,
            &emptySetLayout_), "set layout creation failed");

        // Sets 0, 1, 2 and 4 are the mesh layouts' (view, materials, samplers,
        // GPU scene), so the shared includes keep their set numbers; set 3
        // (lighting on the G-buffer layout) is unused here.
        const std::array setLayouts{
            context.meshLayouts.getGlobalSetLayout(),
            context.meshLayouts.getMaterialSetLayout(),
            context.meshLayouts.getSamplerSetLayout(),
            emptySetLayout_,
            context.meshLayouts.getGpuSceneSetLayout(),
            setLayout_,
        };
        const VkPushConstantRange push{ kFeatureStages, 0, sizeof(Parameters) };
        VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
        layoutInfo.pSetLayouts = setLayouts.data();
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &push;
        require(vkCreatePipelineLayout(context.device, &layoutInfo, nullptr, &layout_),
            "pipeline layout creation failed");

        selectPipeline_ = createComputePipeline("assets/shaders/vgeo_select_comp.spv", layout_);
        finalizePipeline_ =
            createComputePipeline("assets/shaders/vgeo_finalize_comp.spv", layout_);
        reselectPipeline_ =
            createComputePipeline("assets/shaders/vgeo_reselect_comp.spv", layout_);
        seedPipeline_ = createComputePipeline("assets/shaders/vgeo_seed_comp.spv", layout_);
        compactPipeline_ =
            createComputePipeline("assets/shaders/vgeo_compact_comp.spv", layout_);
        if (softwareActive_) {
            softwarePipeline_ =
                createComputePipeline("assets/shaders/vgeo_swraster_comp.spv", layout_);
            const VkShaderModule mergeVertex =
                loadShader("assets/shaders/vgeo_merge_vert.spv");
            const VkShaderModule mergeFragment =
                loadShader("assets/shaders/vgeo_merge_frag.spv");
            try {
                mergePipeline_ = createMeshPipeline(mergeVertex, mergeFragment, true,
                    VK_SHADER_STAGE_VERTEX_BIT);
            } catch (...) {
                vkDestroyShaderModule(context.device, mergeVertex, nullptr);
                vkDestroyShaderModule(context.device, mergeFragment, nullptr);
                throw;
            }
            vkDestroyShaderModule(context.device, mergeVertex, nullptr);
            vkDestroyShaderModule(context.device, mergeFragment, nullptr);
        }
        traversePipelines_[0] =
            createComputePipeline("assets/shaders/vgeo_traverse_comp.spv", layout_);
        traversePipelines_[1] =
            createComputePipeline("assets/shaders/vgeo_traverse_odd_comp.spv", layout_);

        // The pyramid build: a source sampler and one destination level.
        const std::array pyramidBindings{
            VkDescriptorSetLayoutBinding{ 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            VkDescriptorSetLayoutBinding{ 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        };
        VkDescriptorSetLayoutCreateInfo pyramidSetInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        pyramidSetInfo.bindingCount = static_cast<uint32_t>(pyramidBindings.size());
        pyramidSetInfo.pBindings = pyramidBindings.data();
        require(vkCreateDescriptorSetLayout(context.device, &pyramidSetInfo, nullptr,
            &pyramidSetLayout_), "set layout creation failed");
        const VkPushConstantRange pyramidPush{ VK_SHADER_STAGE_COMPUTE_BIT, 0,
            sizeof(PyramidParameters) };
        VkPipelineLayoutCreateInfo pyramidLayoutInfo{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pyramidLayoutInfo.setLayoutCount = 1;
        pyramidLayoutInfo.pSetLayouts = &pyramidSetLayout_;
        pyramidLayoutInfo.pushConstantRangeCount = 1;
        pyramidLayoutInfo.pPushConstantRanges = &pyramidPush;
        require(vkCreatePipelineLayout(context.device, &pyramidLayoutInfo, nullptr,
            &pyramidLayout_), "pipeline layout creation failed");
        pyramidPipeline_ =
            createComputePipeline("assets/shaders/vgeo_pyramid_comp.spv", pyramidLayout_);
        VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        samplerInfo.minFilter = samplerInfo.magFilter = VK_FILTER_NEAREST;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.maxLod = VK_LOD_CLAMP_NONE;
        require(vkCreateSampler(context.device, &samplerInfo, nullptr, &sampler_),
            "sampler creation failed");
        const VkShaderModule mesh = loadShader("assets/shaders/vgeo_raster_mesh.spv");
        const VkShaderModule opaque = loadShader("assets/shaders/visibility_frag.spv");
        const VkShaderModule masked =
            loadShader("assets/shaders/visibility_masked_vgeo_frag.spv");
        try {
            for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
                rasterPipelines_[classIndex] = createMeshPipeline(mesh,
                    (classIndex & 1u) != 0u ? masked : opaque, (classIndex & 2u) != 0u);
            }
        } catch (...) {
            vkDestroyShaderModule(context.device, mesh, nullptr);
            vkDestroyShaderModule(context.device, opaque, nullptr);
            vkDestroyShaderModule(context.device, masked, nullptr);
            throw;
        }
        vkDestroyShaderModule(context.device, mesh, nullptr);
        vkDestroyShaderModule(context.device, opaque, nullptr);
        vkDestroyShaderModule(context.device, masked, nullptr);

        // Only the counters exist from the start (the graph binds them as the
        // draw arguments); the rest waits for the first clustered primitive.
        const VkMemoryPropertyFlags hostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            counters_[frame] = context.allocator.createBuffer(sizeof(Counters),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                hostMemory, true, ProfileMemoryCategory::GpuScene);
            Counters initial{};
            for (uint32_t list = 0; list < ListCount; ++list) {
                initial.drawArguments[list * 3u + 1u] = 1u;
                initial.drawArguments[list * 3u + 2u] = 1u;
            }
            initial.lateDispatch[1] = initial.lateDispatch[2] = 1u;
            std::memcpy(counters_[frame].mapped, &initial, sizeof(initial));
            sets_[frame] = context.descriptors.allocate(setLayout_);
            lateSets_[frame] = context.descriptors.allocate(setLayout_);
        }
        indexedOrder_.reserve(4096);
        if (settings_.shadowCasters) createShadowResources();
    }

    void VulkanClusterGeometryFeature::ensureClusterBuffers() {
        if (clusterBuffers_) return;
        const VulkanFeatureContext& context = *context_;
        const VkMemoryPropertyFlags hostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            items_[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(settings_.itemCapacity) * sizeof(Item),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostMemory, true,
                ProfileMemoryCategory::GpuScene);
            visible_[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(settings_.visibleCapacity) * ListCount *
                    2u * sizeof(uint32_t),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                false, ProfileMemoryCategory::GpuScene);
            retest_[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(settings_.visibleCapacity) * 2u * sizeof(uint32_t),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                false, ProfileMemoryCategory::GpuScene);
            software_[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(softwareCapacity_) * 2u * 2u * sizeof(uint32_t),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                false, ProfileMemoryCategory::GpuScene);
            for (VulkanBufferResource& queue : queues_[frame]) {
                queue = context.allocator.createBuffer(
                    static_cast<VkDeviceSize>(settings_.queueCapacity) * 2u * sizeof(uint32_t),
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                    false, ProfileMemoryCategory::GpuScene);
            }
        }
        clusterBuffers_ = true;
    }

    // Two words per chunk in each of four planes, after the per-block counts
    // of both passes (include/vgeo_common.glsl). Grows in powers of two.
    void VulkanClusterGeometryFeature::ensureMarks(uint32_t chunks) {
        uint32_t wanted = (std::max)(markChunks_, 1024u);
        while (wanted < chunks && wanted < (1u << 30u)) wanted *= 2u;
        if (marks_.buffer != VK_NULL_HANDLE && wanted == markChunks_) return;
        if (marks_.buffer != VK_NULL_HANDLE) context_->scheduler.retire(marks_);
        const VkDeviceSize words = static_cast<VkDeviceSize>(wanted / 1024u) * 5u * 2u +
            static_cast<VkDeviceSize>(wanted) * 2u * 4u;
        marks_ = context_->allocator.createBuffer(words * sizeof(uint32_t),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, ProfileMemoryCategory::GpuScene);
        markChunks_ = wanted;
    }

    void VulkanClusterGeometryFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
        selectPass_ = ids.vgeoSelect;
        reselectPass_ = ids.vgeoReselect;
        lateRasterPass_ = ids.vgeoLateRaster;
        drawArguments_ = ids.vgeoDrawArguments;
        depth_ = ids.depth;
        if (!settings_.enabled || !drawArguments_.isValid()) return;
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            context_->graph.bindExternalBuffer(frame, drawArguments_,
                counters_[frame].buffer, counters_[frame].size);
        }
        // Targets may have been recreated: this frame has no history.
        pyramids_[0].builtSerial = pyramids_[1].builtSerial = 0;
    }

    void VulkanClusterGeometryFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
        if (!settings_.enabled || !selectPass_.isValid()) return;
        graph.registerPass(selectPass_, { this, &selectActive, &executeSelect,
            "gpu.vgeo.select" });
        if (reselectPass_.isValid())
            graph.registerPass(reselectPass_, { this, &lateActive, &executeReselect,
                "gpu.vgeo.reselect" });
        if (lateRasterPass_.isValid())
            graph.registerPass(lateRasterPass_, { this, &lateActive, &executeLateRaster,
                "gpu.vgeo.raster.late", GpuRangePlacement::BeforeBarriers, true });
    }

    void VulkanClusterGeometryFeature::destroyPyramid(Pyramid& pyramid, bool deferred) noexcept {
        if (pyramid.image.image == VK_NULL_HANDLE) return;
        for (const VkImageView view : pyramid.levelViews) {
            if (deferred) context_->scheduler.retireImageView(view);
            else vkDestroyImageView(context_->device, view, nullptr);
        }
        if (deferred) context_->scheduler.retire(pyramid.image);
        else context_->allocator.destroy(pyramid.image);
        pyramid = {};
    }

    void VulkanClusterGeometryFeature::ensurePyramids(VkExtent2D extent) {
        const VkExtent2D pyramidExtent{ (std::max)(1u, (extent.width + 1u) / 2u),
            (std::max)(1u, (extent.height + 1u) / 2u) };
        if (pyramids_[0].extent.width == pyramidExtent.width &&
            pyramids_[0].extent.height == pyramidExtent.height) return;
        // Vulkan mip sizes halve rounding down.
        uint32_t levels = 1;
        for (uint32_t size = (std::max)(pyramidExtent.width, pyramidExtent.height);
                size > 1u; size >>= 1u) ++levels;
        for (Pyramid& pyramid : pyramids_) {
            destroyPyramid(pyramid, true);
            pyramid.image = context_->allocator.createImage2D(pyramidExtent,
                VK_FORMAT_R32_SFLOAT,
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT, ProfileMemoryCategory::GpuScene, levels);
            pyramid.extent = pyramidExtent;
            pyramid.levelViews.resize(levels);
            for (uint32_t level = 0; level < levels; ++level) {
                VkImageViewCreateInfo view{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                view.image = pyramid.image.image;
                view.viewType = VK_IMAGE_VIEW_TYPE_2D;
                view.format = VK_FORMAT_R32_SFLOAT;
                view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, 1u, 0u, 1u };
                require(vkCreateImageView(context_->device, &view, nullptr,
                    &pyramid.levelViews[level]), "pyramid view creation failed");
            }
        }
        // The per-level build sets follow the level count.
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            for (const VkDescriptorSet set : pyramidSets_[frame])
                context_->scheduler.retireDescriptorSet(context_->descriptors, set);
            pyramidSets_[frame].assign(levels, VK_NULL_HANDLE);
            for (VkDescriptorSet& set : pyramidSets_[frame])
                set = context_->descriptors.allocate(pyramidSetLayout_);
        }
    }

    // Points the slot's sets at this frame's buffers and pyramids. The slot's
    // fence has retired, so its sets are free to rewrite.
    void VulkanClusterGeometryFeature::writeSets(uint32_t frame) {
        const Pyramid& current = pyramids_[currentPyramid_];
        const Pyramid& previous = pyramids_[currentPyramid_ ^ 1u];
        const std::array<VkDescriptorBufferInfo, 9> buffers{
            VkDescriptorBufferInfo{ items_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ counters_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ visible_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ retest_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ queues_[frame][0].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ queues_[frame][1].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ software_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ pixels_.buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ marks_.buffer, 0, VK_WHOLE_SIZE },
        };
        const std::array<VkDescriptorImageInfo, 2> pyramidImages{
            VkDescriptorImageInfo{ sampler_, previous.image.view, VK_IMAGE_LAYOUT_GENERAL },
            VkDescriptorImageInfo{ sampler_, current.image.view, VK_IMAGE_LAYOUT_GENERAL },
        };
        // Member scratch: this runs every frame and must not allocate once warm.
        std::vector<VkWriteDescriptorSet>& writes = setWrites_;
        writes.clear();
        writes.reserve(20u + current.levelViews.size() * 2u);
        const auto bufferWrite = [&](VkDescriptorSet set, uint32_t binding, uint32_t buffer) {
            VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            write.dstSet = set;
            write.dstBinding = binding;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &buffers[buffer];
            writes.push_back(write);
        };
        const auto imageWrite = [&](VkDescriptorSet set, uint32_t binding,
            VkDescriptorType type, const VkDescriptorImageInfo* image) {
            VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            write.dstSet = set;
            write.dstBinding = binding;
            write.descriptorCount = 1;
            write.descriptorType = type;
            write.pImageInfo = image;
            writes.push_back(write);
        };
        // The cluster sets are written only in frames with cluster work (the
        // buffers exist from the first of them).
        for (uint32_t pass = 0; pass < 2u && clusterBuffers_ && itemCount_ != 0u; ++pass) {
            const VkDescriptorSet set = pass == 0u ? sets_[frame] : lateSets_[frame];
            bufferWrite(set, 0u, 0u);
            bufferWrite(set, 1u, 1u);
            bufferWrite(set, 2u, 2u);
            imageWrite(set, 3u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                &pyramidImages[pass]);
            bufferWrite(set, 4u, 3u);
            bufferWrite(set, 5u, 4u);
            bufferWrite(set, 6u, 5u);
            bufferWrite(set, 7u, 6u);
            bufferWrite(set, 8u, 7u);
            bufferWrite(set, 9u, 8u);
        }
        // Pyramid build: level 0 reads the scene depth, level n reads the
        // pyramid itself (level n - 1) and writes level n.
        std::vector<VkDescriptorImageInfo>& levelImages = setLevelImages_;
        if (current.image.image == VK_NULL_HANDLE) {
            if (!writes.empty())
                vkUpdateDescriptorSets(context_->device, static_cast<uint32_t>(writes.size()),
                    writes.data(), 0, nullptr);
            return;
        }
        levelImages.assign(current.levelViews.size() * 2u, VkDescriptorImageInfo{});
        const VkImageView depthView = depth_.isValid()
            ? context_->graph.image(frame, depth_).view : VK_NULL_HANDLE;
        for (size_t level = 0; level < current.levelViews.size(); ++level) {
            levelImages[level * 2u] = level == 0u
                ? VkDescriptorImageInfo{ sampler_, depthView,
                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL }
                : VkDescriptorImageInfo{ sampler_, current.image.view,
                    VK_IMAGE_LAYOUT_GENERAL };
            levelImages[level * 2u + 1u] = { VK_NULL_HANDLE, current.levelViews[level],
                VK_IMAGE_LAYOUT_GENERAL };
            if (level == 0u && depthView == VK_NULL_HANDLE) continue;
            imageWrite(pyramidSets_[frame][level], 0u,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &levelImages[level * 2u]);
            imageWrite(pyramidSets_[frame][level], 1u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                &levelImages[level * 2u + 1u]);
        }
        vkUpdateDescriptorSets(context_->device, static_cast<uint32_t>(writes.size()),
            writes.data(), 0, nullptr);
    }

    void VulkanClusterGeometryFeature::destroy() noexcept {
        if (context_ == nullptr) return;
        if (settings_.enabled && settings_.clusters && layout_ != VK_NULL_HANDLE) {
            // The device is idle: every slot's caster counters are final. The
            // peaks cover static scenes, whose shadow views stop updating.
            for (uint32_t kind = 0; kind < ShadowSetCount; ++kind) {
                ShadowSet& set = shadowSets_[kind];
                if (!set.created) continue;
                for (uint32_t frame = 0; frame < FrameCount; ++frame) {
                    const uint32_t* const last =
                        static_cast<const uint32_t*>(set.counters[frame].mapped);
                    if (last == nullptr) continue;
                    uint32_t software = 0;
                    if (set.texels.isValid()) {
                        for (uint32_t list = ShadowSoftwareList; list < set.listCount;
                                list += ShadowViewLists)
                            software +=
                                last[ShadowHeaderWords + set.listCount * 2u + list * 3u];
                    }
                    set.statistics.peakSelectedClusters =
                        (std::max)(set.statistics.peakSelectedClusters,
                            last[ShadowSelectedWord]);
                    set.statistics.peakSoftwareClusters =
                        (std::max)(set.statistics.peakSoftwareClusters, software);
                }
            }
            std::cout << "IRIDIUM_VGEO_STATS {\"items\":" << statistics_.items
                << ",\"candidate_clusters\":" << statistics_.candidateClusters
                << ",\"selected_clusters\":" << statistics_.selectedClusters
                << ",\"retested_clusters\":" << statistics_.retestedClusters
                << ",\"occluded_clusters\":" << statistics_.occludedClusters
                << ",\"tested_clusters\":" << statistics_.testedClusters
                << ",\"visited_nodes\":" << statistics_.visitedNodes
                << ",\"queue_overflow\":" << statistics_.queueOverflow
                << ",\"backface_clusters\":" << statistics_.backfaceClusters
                << ",\"culled_nodes\":" << statistics_.culledNodes
                << ",\"visible\":[";
            for (uint32_t list = 0; list < ListCount; ++list)
                std::cout << (list != 0u ? "," : "") << statistics_.visibleClusters[list];
            std::cout << "],\"overflow\":[";
            for (uint32_t list = 0; list < ListCount; ++list)
                std::cout << (list != 0u ? "," : "") << statistics_.overflowClusters[list];
            std::cout << "],\"software\":[" << statistics_.softwareClusters[0] << ","
                << statistics_.softwareClusters[1] << "],\"software_overflow\":["
                << statistics_.softwareOverflow[0] << "," << statistics_.softwareOverflow[1]
                << "],\"shadow\":[";
            for (uint32_t kind = 0; kind < ShadowSetCount; ++kind) {
                const ShadowStatistics& shadow = shadowSets_[kind].statistics;
                std::cout << (kind != 0u ? "," : "") << "{\"items\":" << shadow.items
                    << ",\"views\":" << shadow.views << ",\"tested\":"
                    << shadow.testedClusters << ",\"selected\":" << shadow.selectedClusters
                    << ",\"visited_nodes\":" << shadow.visitedNodes
                    << ",\"seeded_pairs\":" << shadow.seededPairs
                    << ",\"backface\":" << shadow.backfaceClusters
                    << ",\"queue_overflow\":" << shadow.queueOverflow
                    << ",\"overflow\":" << shadow.overflowClusters << ",\"software\":"
                    << shadow.softwareClusters << ",\"peak_selected\":"
                    << shadow.peakSelectedClusters << ",\"peak_software\":"
                    << shadow.peakSoftwareClusters << "}";
            }
            std::cout << "]}" << std::endl;
        }
        const VkDevice device = context_->device;
        for (Pyramid& pyramid : pyramids_) destroyPyramid(pyramid, false);
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            context_->allocator.destroy(items_[frame]);
            context_->allocator.destroy(counters_[frame]);
            context_->allocator.destroy(visible_[frame]);
            context_->allocator.destroy(retest_[frame]);
            context_->allocator.destroy(software_[frame]);
            software_[frame] = {};
            for (ShadowSet& set : shadowSets_) {
                context_->allocator.destroy(set.items[frame]);
                context_->allocator.destroy(set.counters[frame]);
                context_->allocator.destroy(set.visible[frame]);
                context_->allocator.destroy(set.viewRecords[frame]);
                set.viewRecords[frame] = {};
                set.items[frame] = {};
                set.counters[frame] = {};
                set.visible[frame] = {};
            }
            for (VulkanBufferResource& queue : queues_[frame]) {
                context_->allocator.destroy(queue);
                queue = {};
            }
            items_[frame] = {};
            counters_[frame] = {};
            visible_[frame] = {};
            retest_[frame] = {};
            pyramidSets_[frame].clear();
        }
        for (ShadowSet& set : shadowSets_) {
            context_->allocator.destroy(set.texels);
            set.texels = {};
            set.texelResolution = 0;
        }
        for (VkPipeline& pipeline : rasterPipelines_) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        for (uint32_t front = 0; front < 2u; ++front) {
            for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
                VkPipeline& pipeline = shadowPipelines_[front][classIndex];
                // The two-sided classes share one pipeline between the faces.
                const bool shared = front == 1u && (classIndex & 2u) != 0u;
                if (pipeline != VK_NULL_HANDLE && !shared)
                    vkDestroyPipeline(device, pipeline, nullptr);
                pipeline = VK_NULL_HANDLE;
            }
        }
        for (VkPipeline& pipeline : probePipelines_) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        for (VkPipeline& pipeline : virtualPipelines_) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        context_->allocator.destroy(pixels_);
        pixels_ = {};
        context_->allocator.destroy(marks_);
        marks_ = {};
        markChunks_ = 0;
        clusterBuffers_ = false;
        pixelsExtent_ = {};
        for (VkPipeline* pipeline : { &selectPipeline_, &finalizePipeline_, &compactPipeline_,
                 &softwarePipeline_, &mergePipeline_,
                 &reselectPipeline_, &pyramidPipeline_, &seedPipeline_,
                 &traversePipelines_[0], &traversePipelines_[1], &shadowSelectPipeline_,
                 &shadowSeedPipeline_, &shadowTraversePipelines_[0],
                 &shadowTraversePipelines_[1],
                 &shadowFinalizePipeline_, &shadowSoftwarePipeline_, &shadowMergePipeline_,
                 &virtualSeedPipeline_, &virtualFinalizePipeline_,
                 &virtualTraversePipelines_[0], &virtualTraversePipelines_[1] }) {
            if (*pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, *pipeline, nullptr);
            *pipeline = VK_NULL_HANDLE;
        }
        if (sampler_ != VK_NULL_HANDLE) vkDestroySampler(device, sampler_, nullptr);
        for (VkPipelineLayout* layout : { &layout_, &pyramidLayout_, &shadowLayout_,
                 &probeLayout_, &virtualLayout_ }) {
            if (*layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, *layout, nullptr);
            *layout = VK_NULL_HANDLE;
        }
        for (VkDescriptorSetLayout* layout : { &setLayout_, &emptySetLayout_,
                 &pyramidSetLayout_ }) {
            if (*layout != VK_NULL_HANDLE)
                vkDestroyDescriptorSetLayout(device, *layout, nullptr);
            *layout = VK_NULL_HANDLE;
        }
        sampler_ = VK_NULL_HANDLE;
        context_ = nullptr;
    }

    // The per-pixel buffer follows the render extent (eight bytes a pixel);
    // without the hybrid it is a placeholder for the binding.
    void VulkanClusterGeometryFeature::ensurePixels(VkExtent2D extent) {
        const VkExtent2D wanted = softwareActive_ ? extent : VkExtent2D{ 1u, 1u };
        if (pixels_.buffer != VK_NULL_HANDLE && pixelsExtent_.width == wanted.width &&
            pixelsExtent_.height == wanted.height) return;
        if (pixels_.buffer != VK_NULL_HANDLE) context_->scheduler.retire(pixels_);
        pixels_ = context_->allocator.createBuffer(
            static_cast<VkDeviceSize>(wanted.width) * wanted.height * sizeof(uint64_t) +
                tileMarkBytes(wanted.width, wanted.height),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, ProfileMemoryCategory::GpuScene);
        pixelsExtent_ = wanted;
        pixelsFresh_ = true;
    }

} // namespace Iridium
