#include "renderer/vulkan/VulkanClusterGeometryFeature.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VkContext.h"
#include "renderer/vulkan/VulkanGpuSceneState.h"
#include "renderer/vulkan/VulkanMeshLayouts.h"
#include "renderer/vulkan/VulkanRenderGraphExecutor.h"
#include "renderer/vulkan/VulkanResourceRegistry.h"
#include "utils/File.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace Iridium {

    namespace {

        constexpr uint32_t kChunkClusters = 64;
        constexpr uint32_t kDispatchWidth = 1024;
        constexpr VkShaderStageFlags kFeatureStages =
            VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_MESH_BIT_EXT;

        void require(VkResult result, const char* what) {
            if (result != VK_SUCCESS)
                throw std::runtime_error(std::string("Virtualized geometry: ") + what);
        }

    } // namespace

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

    VkPipeline VulkanClusterGeometryFeature::createComputePipeline(const char* path) const {
        const VkShaderModule shader = loadShader(path);
        VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
            VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr };
        info.layout = layout_;
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkResult result = vkCreateComputePipelines(context_->device,
            context_->pipelineCache, 1, &info, nullptr, &pipeline);
        vkDestroyShaderModule(context_->device, shader, nullptr);
        require(result, "compute pipeline creation failed");
        return pipeline;
    }

    VkPipeline VulkanClusterGeometryFeature::createMeshPipeline(VkShaderModule mesh,
        VkShaderModule fragment, bool twoSided) const {
        const std::array stages{
            VkPipelineShaderStageCreateInfo{
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                VK_SHADER_STAGE_MESH_BIT_EXT, mesh, "main", nullptr },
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

        std::array<VkDescriptorSetLayoutBinding, 3> bindings{};
        for (uint32_t binding = 0; binding < bindings.size(); ++binding) {
            bindings[binding] = { binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u,
                kFeatureStages, nullptr };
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

        selectPipeline_ = createComputePipeline("assets/shaders/vgeo_select_comp.spv");
        finalizePipeline_ = createComputePipeline("assets/shaders/vgeo_finalize_comp.spv");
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

        const VkMemoryPropertyFlags hostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            items_[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(settings_.itemCapacity) * sizeof(Item),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostMemory, true,
                ProfileMemoryCategory::GpuScene);
            counters_[frame] = context.allocator.createBuffer(sizeof(Counters),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                hostMemory, true, ProfileMemoryCategory::GpuScene);
            visible_[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(settings_.visibleCapacity) * ClassCount *
                    2u * sizeof(uint32_t),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                false, ProfileMemoryCategory::GpuScene);
            Counters initial{};
            for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
                initial.drawArguments[classIndex * 3u + 1u] = 1u;
                initial.drawArguments[classIndex * 3u + 2u] = 1u;
            }
            std::memcpy(counters_[frame].mapped, &initial, sizeof(initial));

            sets_[frame] = context.descriptors.allocate(setLayout_);
            const std::array<VkDescriptorBufferInfo, 3> buffers{
                VkDescriptorBufferInfo{ items_[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ counters_[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ visible_[frame].buffer, 0, VK_WHOLE_SIZE },
            };
            std::array<VkWriteDescriptorSet, 3> writes{};
            for (uint32_t binding = 0; binding < writes.size(); ++binding) {
                writes[binding] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[binding].dstSet = sets_[frame];
                writes[binding].dstBinding = binding;
                writes[binding].descriptorCount = 1;
                writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[binding].pBufferInfo = &buffers[binding];
            }
            vkUpdateDescriptorSets(context.device, static_cast<uint32_t>(writes.size()),
                writes.data(), 0, nullptr);
        }
        indexedOrder_.reserve(4096);
    }

    void VulkanClusterGeometryFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
        selectPass_ = ids.vgeoSelect;
        drawArguments_ = ids.vgeoDrawArguments;
        if (!settings_.enabled || !drawArguments_.isValid()) return;
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            context_->graph.bindExternalBuffer(frame, drawArguments_,
                counters_[frame].buffer, counters_[frame].size);
        }
    }

    void VulkanClusterGeometryFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
        if (settings_.enabled && selectPass_.isValid()) {
            graph.registerPass(selectPass_, { this, &selectActive, &executeSelect,
                "gpu.vgeo.select" });
        }
    }

    void VulkanClusterGeometryFeature::destroy() noexcept {
        if (context_ == nullptr) return;
        if (settings_.enabled && layout_ != VK_NULL_HANDLE) {
            std::cout << "IRIDIUM_VGEO_STATS {\"items\":" << statistics_.items
                << ",\"candidate_clusters\":" << statistics_.candidateClusters
                << ",\"selected_clusters\":" << statistics_.selectedClusters
                << ",\"visible\":[" << statistics_.visibleClusters[0] << ','
                << statistics_.visibleClusters[1] << ',' << statistics_.visibleClusters[2]
                << ',' << statistics_.visibleClusters[3] << "],\"overflow\":["
                << statistics_.overflowClusters[0] << ',' << statistics_.overflowClusters[1]
                << ',' << statistics_.overflowClusters[2] << ','
                << statistics_.overflowClusters[3] << "]}" << std::endl;
        }
        const VkDevice device = context_->device;
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            context_->allocator.destroy(items_[frame]);
            context_->allocator.destroy(counters_[frame]);
            context_->allocator.destroy(visible_[frame]);
            items_[frame] = {};
            counters_[frame] = {};
            visible_[frame] = {};
        }
        for (VkPipeline& pipeline : rasterPipelines_) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        if (selectPipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device, selectPipeline_, nullptr);
        if (finalizePipeline_ != VK_NULL_HANDLE)
            vkDestroyPipeline(device, finalizePipeline_, nullptr);
        if (layout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, layout_, nullptr);
        if (setLayout_ != VK_NULL_HANDLE)
            vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
        if (emptySetLayout_ != VK_NULL_HANDLE)
            vkDestroyDescriptorSetLayout(device, emptySetLayout_, nullptr);
        selectPipeline_ = finalizePipeline_ = VK_NULL_HANDLE;
        layout_ = VK_NULL_HANDLE;
        setLayout_ = emptySetLayout_ = VK_NULL_HANDLE;
        context_ = nullptr;
    }

    std::span<const uint32_t> VulkanClusterGeometryFeature::plan(uint32_t frame,
        const OpaqueSubmission& submission, const VulkanIndirectScene& scene,
        VkDescriptorSet globalSet, VkExtent2D extent) {
        plannedFrame_ = UINT32_MAX;
        itemCount_ = 0;
        totalChunks_ = 0;
        classMask_ = 0;
        if (!settings_.enabled || layout_ == VK_NULL_HANDLE) return submission.order;

        // The slot's counters are two frames old and its fence has retired:
        // read them for the statistics, then reset them for this frame.
        Counters* const counters = static_cast<Counters*>(counters_[frame].mapped);
        for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
            statistics_.visibleClusters[classIndex] = counters->visible[classIndex];
            statistics_.overflowClusters[classIndex] = counters->overflow[classIndex];
            counters->visible[classIndex] = 0;
            counters->overflow[classIndex] = 0;
            counters->drawArguments[classIndex * 3u] = 0;
            counters->drawArguments[classIndex * 3u + 1u] = 1;
            counters->drawArguments[classIndex * 3u + 2u] = 1;
        }
        statistics_.selectedClusters = counters->selected;
        counters->selected = 0;

        const uint32_t primitiveCount = scene.published.primitives;
        const uint32_t geometryCount = scene.published.geometries;
        Item* const items = static_cast<Item*>(items_[frame].mapped);
        indexedOrder_.clear();
        uint32_t resolvedHandle = UINT32_MAX;
        VulkanGeometryClusterAddress resolved{};
        uint64_t candidateClusters = 0;
        for (const uint32_t entry : submission.order) {
            if (OpaqueSubmission::isDirect(entry) || entry >= primitiveCount) {
                indexedOrder_.push_back(entry);
                continue;
            }
            const GpuScenePrimitiveRecord& primitive = scene.primitives[entry];
            if (primitive.binding.y >= geometryCount) {
                indexedOrder_.push_back(entry);
                continue;
            }
            const GpuSceneGeometryRecord& geometry = scene.geometries[primitive.binding.y];
            if (geometry.storage.x != resolvedHandle) {
                resolvedHandle = geometry.storage.x;
                resolved = context_->resources.geometryClusters(resolvedHandle);
            }
            const uint32_t chunks = (resolved.clusterCount + kChunkClusters - 1u) / kChunkClusters;
            if (resolved.clusterCount == 0 || itemCount_ == settings_.itemCapacity ||
                chunks > UINT32_MAX - totalChunks_) {
                indexedOrder_.push_back(entry);
                continue;
            }
            // Clustered: it leaves the indexed order whether or not it is in
            // view; off-screen instances cost nothing here.
            if (!submission.cpuVisibility.empty() && !submission.cpuVisible(entry)) continue;
            const uint32_t classIndex =
                ((primitive.state.y & GpuScenePrimitiveAlphaMask) != 0u ? 1u : 0u) |
                ((primitive.state.y & GpuScenePrimitiveTwoSided) != 0u ? 2u : 0u);
            items[itemCount_++] = {
                .primitiveIndex = entry,
                .firstChunk = totalChunks_,
                .clusterData = resolved.data,
                .clusterCount = resolved.clusterCount,
                .classIndex = classIndex,
                .baseVertex = geometry.draw.z,
                .geometryIndex = primitive.binding.y,
            };
            totalChunks_ += chunks;
            classMask_ |= 1u << classIndex;
            candidateClusters += resolved.clusterCount;
        }
        statistics_.items = itemCount_;
        statistics_.candidateClusters = candidateClusters;
        plannedFrame_ = frame;
        globalSet_ = globalSet;
        extent_ = extent;
        return indexedOrder_;
    }

    VulkanClusterGeometryFeature::Parameters VulkanClusterGeometryFeature::parameters(
        uint32_t classIndex) const noexcept {
        return {
            .errorPixels = settings_.errorPixels,
            .viewportHeight = static_cast<float>(extent_.height),
            .itemCount = itemCount_,
            .totalChunks = totalChunks_,
            .capacity = settings_.visibleCapacity,
            .classIndex = classIndex,
            .debugMode = 0,
            .reserved = 0,
        };
    }

    bool VulkanClusterGeometryFeature::selectActive(void* owner,
        const VulkanFrameRecordContext& frame) {
        const auto& self = *static_cast<const VulkanClusterGeometryFeature*>(owner);
        return self.plannedFrame_ == frame.frameIndex && self.itemCount_ != 0;
    }

    void VulkanClusterGeometryFeature::executeSelect(void* owner, VulkanPassContext& context) {
        static_cast<VulkanClusterGeometryFeature*>(owner)->recordSelect(
            context.commandBuffer, context.frame.frameIndex);
    }

    void VulkanClusterGeometryFeature::recordSelect(VkCommandBuffer cmd, uint32_t frame) {
        const auto bufferBarrier = [&](const VulkanBufferResource& buffer,
            VkAccessFlags source, VkAccessFlags destination) {
            VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
            barrier.srcAccessMask = source;
            barrier.dstAccessMask = destination;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = buffer.buffer;
            barrier.size = VK_WHOLE_SIZE;
            return barrier;
        };
        // Host writes (work items, reset counters) before the compute reads.
        const std::array hostBarriers{
            bufferBarrier(items_[frame], VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(counters_[frame], VK_ACCESS_HOST_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
            static_cast<uint32_t>(hostBarriers.size()), hostBarriers.data(), 0, nullptr);

        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0u, 1u,
            &globalSet_, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 5u, 1u,
            &sets_[frame], 0u, nullptr);
        const Parameters push = parameters(0);
        vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, selectPipeline_);
        vkCmdDispatch(cmd, (std::min)(totalChunks_, kDispatchWidth),
            (totalChunks_ + kDispatchWidth - 1u) / kDispatchWidth, 1u);

        const VkBufferMemoryBarrier countersReady = bufferBarrier(counters_[frame],
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &countersReady, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, finalizePipeline_);
        vkCmdDispatch(cmd, 1u, 1u, 1u);

        // The mesh stage reads the visible lists; the draw reads its
        // arguments (the executor also orders the declared arguments buffer).
        const std::array drawBarriers{
            bufferBarrier(visible_[frame], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(counters_[frame], VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
            0, 0, nullptr, static_cast<uint32_t>(drawBarriers.size()),
            drawBarriers.data(), 0, nullptr);
    }

    void VulkanClusterGeometryFeature::recordRaster(VkCommandBuffer cmd, uint32_t frame) {
        if (plannedFrame_ != frame || itemCount_ == 0) return;
        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0u, 1u,
            &globalSet_, 0u, nullptr);
        context_->resources.bindMaterialDescriptors(cmd, frame, layout_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 5u, 1u,
            &sets_[frame], 0u, nullptr);
        for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
            if ((classMask_ & (1u << classIndex)) == 0u) continue;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                rasterPipelines_[classIndex]);
            const Parameters push = parameters(classIndex);
            vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
            drawMeshTasksIndirect_(cmd, counters_[frame].buffer,
                offsetof(Counters, drawArguments) + classIndex * 3u * sizeof(uint32_t),
                1u, 3u * sizeof(uint32_t));
        }
    }

} // namespace Iridium
