#include "renderer/vulkan/VulkanClusterGeometryFeature.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VkContext.h"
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

namespace Iridium {

    namespace {

        constexpr uint32_t kChunkClusters = 64;
        constexpr uint32_t kDispatchWidth = 1024;
        // The fragment stage is the software raster merge (M8.6).
        // The vertex stage is the software raster merge's (it reads the tile
        // marks).
        constexpr VkShaderStageFlags kFeatureStages = VK_SHADER_STAGE_COMPUTE_BIT |
            VK_SHADER_STAGE_MESH_BIT_EXT | VK_SHADER_STAGE_FRAGMENT_BIT |
            VK_SHADER_STAGE_VERTEX_BIT;

        // Bytes of tile marks after the per-pixel words: one bit per 64-pixel
        // tile (include/vgeo_software_tiles.glsl), in whole 64-bit words.
        constexpr VkDeviceSize tileMarkBytes(uint32_t width, uint32_t height) {
            const VkDeviceSize tiles = static_cast<VkDeviceSize>((width + 63u) / 64u) *
                ((height + 63u) / 64u);
            return (tiles + 63u) / 64u * 8u;
        }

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
                // --geometry-path auto: clustered models draw through indexed.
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

        std::array<VkDescriptorSetLayoutBinding, 9> bindings{};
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

    VkPipeline VulkanClusterGeometryFeature::createShadowPipeline(VkShaderModule mesh,
        VkShaderModule fragment, bool merge) const {
        std::array<VkPipelineShaderStageCreateInfo, 2> stages{
            VkPipelineShaderStageCreateInfo{
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                merge ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_MESH_BIT_EXT,
                mesh, "main", nullptr },
            VkPipelineShaderStageCreateInfo{
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr },
        };
        VkPipelineViewportStateCreateInfo viewport{
            VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        // As VulkanDirectionalShadowMap's pipelines (dynamic depth bias, depth
        // LessOrEqual) except that no face is culled: with back-face culling
        // the cluster casters left lit patches under Intel Sponza's vaults
        // that the full-detail indexed casters shadow, for a reason not yet
        // found; drawing both faces matches the indexed result on every
        // fixture and cannot leak light.
        VkPipelineRasterizationStateCreateInfo raster{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
        // The merge writes depths that already carry their bias.
        raster.depthBiasEnable = merge ? VK_FALSE : VK_TRUE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth{
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        depth.depthTestEnable = VK_TRUE;
        depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendStateCreateInfo blend{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        const std::array dynamicStates{ VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
            VK_DYNAMIC_STATE_DEPTH_BIAS };
        VkPipelineDynamicStateCreateInfo dynamic{
            VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dynamic.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size()) -
            (merge ? 1u : 0u);
        dynamic.pDynamicStates = dynamicStates.data();
        VkPipelineVertexInputStateCreateInfo vertexInput{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo assembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineRenderingCreateInfo rendering{
            VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

        VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        info.pNext = &rendering;
        // Opaque casters have no fragment stage.
        info.stageCount = fragment != VK_NULL_HANDLE ? 2u : 1u;
        info.pStages = stages.data();
        if (merge) {
            info.pVertexInputState = &vertexInput;
            info.pInputAssemblyState = &assembly;
        }
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = shadowLayout_;
        VkPipeline pipeline = VK_NULL_HANDLE;
        require(vkCreateGraphicsPipelines(context_->device, context_->pipelineCache, 1,
            &info, nullptr, &pipeline), "shadow mesh pipeline creation failed");
        return pipeline;
    }

    void VulkanClusterGeometryFeature::createShadowResources() {
        const VulkanFeatureContext& context = *context_;
        // The feature's set layouts with the shadow shaders' own push block.
        const std::array setLayouts{
            context.meshLayouts.getGlobalSetLayout(),
            context.meshLayouts.getMaterialSetLayout(),
            context.meshLayouts.getSamplerSetLayout(),
            emptySetLayout_,
            context.meshLayouts.getGpuSceneSetLayout(),
            setLayout_,
        };
        const VkPushConstantRange push{ kFeatureStages, 0, sizeof(ShadowParameters) };
        VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
        layoutInfo.pSetLayouts = setLayouts.data();
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &push;
        require(vkCreatePipelineLayout(context.device, &layoutInfo, nullptr, &shadowLayout_),
            "shadow pipeline layout creation failed");
        shadowSelectPipeline_ =
            createComputePipeline("assets/shaders/vgeo_shadow_select_comp.spv", shadowLayout_);
        shadowFinalizePipeline_ =
            createComputePipeline("assets/shaders/vgeo_shadow_finalize_comp.spv", shadowLayout_);
        const VkShaderModule mesh = loadShader("assets/shaders/vgeo_shadow_raster_mesh.spv");
        const VkShaderModule masked = loadShader("assets/shaders/vgeo_shadow_mask_frag.spv");
        try {
            for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
                shadowPipelines_[classIndex] = createShadowPipeline(mesh,
                    (classIndex & 1u) != 0u ? masked : VK_NULL_HANDLE);
            }
        } catch (...) {
            vkDestroyShaderModule(context.device, mesh, nullptr);
            vkDestroyShaderModule(context.device, masked, nullptr);
            throw;
        }
        vkDestroyShaderModule(context.device, mesh, nullptr);
        vkDestroyShaderModule(context.device, masked, nullptr);
        if (settings_.shadowSoftwareRaster && context.vk.hasFragmentStores()) {
            shadowSoftwarePipeline_ = createComputePipeline(
                "assets/shaders/vgeo_shadow_swraster_comp.spv", shadowLayout_);
            const VkShaderModule vertex =
                loadShader("assets/shaders/vgeo_shadow_merge_vert.spv");
            const VkShaderModule merge = loadShader("assets/shaders/vgeo_shadow_merge_frag.spv");
            try {
                shadowMergePipeline_ = createShadowPipeline(vertex, merge, true);
            } catch (...) {
                vkDestroyShaderModule(context.device, vertex, nullptr);
                vkDestroyShaderModule(context.device, merge, nullptr);
                throw;
            }
            vkDestroyShaderModule(context.device, vertex, nullptr);
            vkDestroyShaderModule(context.device, merge, nullptr);
        }

        const uint32_t listCapacities[ShadowSetCount]{ settings_.shadowListCapacity,
            8192u, 4096u, 16384u };
        for (uint32_t kind = 0; kind < ShadowSetCount; ++kind) {
            ShadowSet& set = shadowSets_[kind];
            set.viewCapacity = shadowViewCapacity(static_cast<ShadowSetKind>(kind));
            set.listCapacity = (std::min)(listCapacities[kind],
                context.vk.maxMeshWorkGroupCount());
            set.listCount = set.viewCapacity * ClassCount;
        }
    }

    // A set's buffers are created the first time its owner has cluster
    // casters (a scene without spot or point lights never pays for theirs).
    void VulkanClusterGeometryFeature::ensureShadowSet(ShadowSet& set, ShadowSetKind kind,
        uint32_t softwareResolution) {
        if (set.created) return;
        const VulkanFeatureContext& context = *context_;
        // The software texel buffer exists from the set's first use, so its
        // descriptor is never written into a set a frame in flight has bound.
        if (kind == ShadowSetKind::Directional && shadowSoftwarePipeline_ != VK_NULL_HANDLE &&
                softwareResolution != 0u && softwareResolution <= 8192u) {
            set.texelResolution = softwareResolution;
            set.texelsStale = true;
            set.texels = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(softwareResolution) * softwareResolution *
                    sizeof(uint32_t) + tileMarkBytes(softwareResolution, softwareResolution),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, ProfileMemoryCategory::GpuScene);
        }
        const VkMemoryPropertyFlags hostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        // Header, counts, overflows and draw words per list, then a
        // VkDrawIndirectCommand per view for the software merge.
        const VkDeviceSize counterBytes = (ShadowHeaderWords + set.listCount * 5u +
            set.viewCapacity * 4u) * sizeof(uint32_t);
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            set.items[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(settings_.itemCapacity) * sizeof(Item),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostMemory, true,
                ProfileMemoryCategory::GpuScene);
            set.counters[frame] = context.allocator.createBuffer(counterBytes,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                hostMemory, true, ProfileMemoryCategory::GpuScene);
            set.visible[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(set.listCapacity) * set.listCount *
                    2u * sizeof(uint32_t),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                false, ProfileMemoryCategory::GpuScene);
            std::memset(set.counters[frame].mapped, 0, static_cast<size_t>(counterBytes));
            // Bindings 3 to 6 (pyramid, retest list, node queues) are not
            // used by the shadow shaders and stay unwritten.
            set.sets[frame] = context.descriptors.allocate(setLayout_);
            const std::array<VkDescriptorBufferInfo, 3> buffers{
                VkDescriptorBufferInfo{ set.items[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ set.counters[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ set.visible[frame].buffer, 0, VK_WHOLE_SIZE },
            };
            std::array<VkWriteDescriptorSet, 3> writes{};
            for (uint32_t binding = 0; binding < writes.size(); ++binding) {
                writes[binding] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[binding].dstSet = set.sets[frame];
                writes[binding].dstBinding = binding;
                writes[binding].descriptorCount = 1;
                writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[binding].pBufferInfo = &buffers[binding];
            }
            vkUpdateDescriptorSets(context.device, static_cast<uint32_t>(writes.size()),
                writes.data(), 0, nullptr);
            if (set.texels.isValid()) {
                const VkDescriptorBufferInfo texels{ set.texels.buffer, 0, VK_WHOLE_SIZE };
                VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                write.dstSet = set.sets[frame];
                write.dstBinding = 8u;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                write.pBufferInfo = &texels;
                vkUpdateDescriptorSets(context.device, 1u, &write, 0, nullptr);
            }
        }
        set.indexed.reserve(4096);
        set.views.reserve(set.viewCapacity);
        set.created = true;
    }

    VulkanClusterGeometryFeature::ShadowView VulkanClusterGeometryFeature::perspectiveShadowView(
        const float* m, float resolution, uint32_t key) noexcept {
        ShadowView view;
        std::memcpy(view.worldToClip, m, sizeof(view.worldToClip));
        view.key = key;
        // Clip rows of the column-major matrix: row r is (m[r], m[4+r], m[8+r], m[12+r]).
        const auto row = [m](int r) {
            return std::array<float, 4>{ m[r], m[4 + r], m[8 + r], m[12 + r] };
        };
        const std::array<float, 4> x = row(0), y = row(1), w = row(3);
        // The view position is where clip x, y and w are all zero: solve the
        // 3x3 system (Cramer's rule).
        const auto det3 = [](const float a[3], const float b[3], const float c[3]) {
            return a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
                a[2] * (b[0] * c[1] - b[1] * c[0]);
        };
        const float determinant = det3(x.data(), y.data(), w.data());
        if (std::abs(determinant) > 1.0e-20f) {
            const float rhs[3]{ -x[3], -y[3], -w[3] };
            for (int axis = 0; axis < 3; ++axis) {
                float a[3]{ x[0], x[1], x[2] }, b[3]{ y[0], y[1], y[2] }, c[3]{ w[0], w[1], w[2] };
                a[axis] = rhs[0];
                b[axis] = rhs[1];
                c[axis] = rhs[2];
                view.viewPosition[axis] = det3(a, b, c) / determinant;
            }
        }
        const float focal = std::sqrt(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]) /
            (std::max)(std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), 1.0e-20f);
        view.texelsAtUnitDistance = 0.5f * resolution * focal;
        return view;
    }

    bool VulkanClusterGeometryFeature::clustered(const VulkanIndirectScene& scene,
        uint32_t primitiveIndex) const {
        if (!settings_.clusters || primitiveIndex >= scene.published.primitives) return false;
        const GpuScenePrimitiveRecord& primitive = scene.primitives[primitiveIndex];
        if (primitive.binding.y >= scene.published.geometries) return false;
        return context_->resources.geometryClusters(
            scene.geometries[primitive.binding.y].storage.x).clusterCount != 0;
    }

    std::span<const uint32_t> VulkanClusterGeometryFeature::planShadowCasters(
        ShadowSetKind kind, uint32_t frame, std::span<const uint32_t> primitives,
        const VulkanIndirectScene& scene, std::span<const ShadowView> views) {
        ShadowSet& set = shadowSets_[static_cast<uint32_t>(kind)];
        set.plannedFrame = UINT32_MAX;
        set.itemCount = 0;
        set.chunks = 0;
        set.classMask = 0;
        set.software = false;
        set.views.clear();
        if (!shadowCastersEnabled() || views.empty() || views.size() > set.viewCapacity)
            return primitives;
        // Nothing clustered among the casters: leave the set uncreated.
        if (!set.created && std::none_of(primitives.begin(), primitives.end(),
                [&](uint32_t primitive) { return clustered(scene, primitive); }))
            return primitives;
        ensureShadowSet(set, kind, views.front().softwareResolution);
        // Software casters this frame: every view at the texel buffer's
        // resolution (the owner calls recordShadowSoftware for each).
        set.software = set.texels.isValid() && std::all_of(views.begin(), views.end(),
            [&](const ShadowView& view) {
                return view.softwareResolution == set.texelResolution &&
                    view.worldUnitsPerTexel > 0.0f;
            });

        // As plan(): the slot's counters are from its previous use.
        uint32_t* const counters = static_cast<uint32_t*>(set.counters[frame].mapped);
        set.statistics.testedClusters = counters[0];
        set.statistics.selectedClusters = counters[1];
        set.statistics.overflowClusters = 0;
        set.statistics.softwareClusters = 0;
        for (uint32_t list = 0; list < set.listCount; ++list) {
            set.statistics.overflowClusters += counters[ShadowHeaderWords + set.listCount + list];
            // The draw word holds the clamped count of the list's previous use.
            if (kind == ShadowSetKind::Directional && set.texels.isValid() &&
                    list % ClassCount == 2u)
                set.statistics.softwareClusters +=
                    counters[ShadowHeaderWords + set.listCount * 2u + list * 3u];
        }

        std::memset(counters, 0,
            (ShadowHeaderWords + set.listCount * 2u) * sizeof(uint32_t));
        for (uint32_t list = 0; list < set.listCount; ++list) {
            uint32_t* const draw =
                counters + ShadowHeaderWords + set.listCount * 2u + list * 3u;
            draw[0] = 0;
            draw[1] = draw[2] = 1;
        }

        Item* const items = static_cast<Item*>(set.items[frame].mapped);
        set.indexed.clear();
        uint32_t resolvedHandle = UINT32_MAX;
        VulkanGeometryClusterAddress resolved{};
        for (const uint32_t entry : primitives) {
            if (entry >= scene.published.primitives) {
                set.indexed.push_back(entry);
                continue;
            }
            const GpuScenePrimitiveRecord& primitive = scene.primitives[entry];
            if (primitive.binding.y >= scene.published.geometries) {
                set.indexed.push_back(entry);
                continue;
            }
            const GpuSceneGeometryRecord& geometry = scene.geometries[primitive.binding.y];
            if (geometry.storage.x != resolvedHandle) {
                resolvedHandle = geometry.storage.x;
                resolved = context_->resources.geometryClusters(resolvedHandle);
            }
            const uint32_t chunks = (resolved.clusterCount + kChunkClusters - 1u) / kChunkClusters;
            if (resolved.clusterCount == 0 || set.itemCount == settings_.itemCapacity ||
                chunks > UINT32_MAX - set.chunks) {
                set.indexed.push_back(entry);
                continue;
            }
            // As the indexed caster path (VulkanIndirectViewCuller): a caster's
            // alpha mode is its material's. Sidedness matters only to the
            // probe set: shadow cluster casters cull no faces.
            uint32_t classIndex =
                (primitive.state.y & GpuScenePrimitiveAlphaMask) != 0u ? 1u : 0u;
            if (const VulkanMaterialPayload* material = context_->resources.materials().get(
                    MaterialHandle{ primitive.binding.z })) {
                classIndex = material->packed.alphaMode == 1u ? 1u : 0u;
                if (kind == ShadowSetKind::Probe && material->packed.doubleSided != 0u)
                    classIndex |= 2u;
            }
            items[set.itemCount++] = {
                .primitiveIndex = entry,
                .firstChunk = set.chunks,
                .clusterData = resolved.data,
                .clusterCount = resolved.clusterCount,
                .classIndex = classIndex,
                .baseVertex = geometry.draw.z,
                .geometryIndex = primitive.binding.y,
            };
            set.chunks += chunks;
            set.classMask |= 1u << classIndex;
        }
        set.views.assign(views.begin(), views.end());
        set.statistics.items = set.itemCount;
        set.statistics.views = static_cast<uint32_t>(views.size());
        set.plannedFrame = frame;
        return set.indexed;
    }

    VulkanClusterGeometryFeature::ShadowParameters
        VulkanClusterGeometryFeature::shadowParameters(const ShadowSet& set, uint32_t view,
            uint32_t classIndex) const noexcept {
        const ShadowView& source = set.views[view];
        ShadowParameters parameters{};
        std::memcpy(parameters.worldToClip, source.worldToClip,
            sizeof(parameters.worldToClip));
        // A probe face is a colour view: the main view's cut, in its texels.
        parameters.errorTexels = &set == &shadowSets_[static_cast<uint32_t>(
            ShadowSetKind::Probe)] ? settings_.errorPixels : settings_.shadowErrorTexels;
        parameters.excludedInstance = source.excludedInstance;
        parameters.softwareResolution = set.software ? set.texelResolution : 0u;
        parameters.softwareTexels = settings_.softwareTrianglePixels;
        parameters.worldUnitsPerTexel = source.worldUnitsPerTexel;
        parameters.itemCount = set.itemCount;
        parameters.totalChunks = set.chunks;
        parameters.capacity = set.listCapacity;
        parameters.listBase = view * ClassCount;
        parameters.classIndex = classIndex;
        parameters.listCount = set.listCount;
        parameters.viewPositionScale[0] = source.viewPosition[0];
        parameters.viewPositionScale[1] = source.viewPosition[1];
        parameters.viewPositionScale[2] = source.viewPosition[2];
        parameters.viewPositionScale[3] = source.texelsAtUnitDistance;
        return parameters;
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
        const std::array<VkDescriptorBufferInfo, 8> buffers{
            VkDescriptorBufferInfo{ items_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ counters_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ visible_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ retest_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ queues_[frame][0].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ queues_[frame][1].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ software_[frame].buffer, 0, VK_WHOLE_SIZE },
            VkDescriptorBufferInfo{ pixels_.buffer, 0, VK_WHOLE_SIZE },
        };
        const std::array<VkDescriptorImageInfo, 2> pyramidImages{
            VkDescriptorImageInfo{ sampler_, previous.image.view, VK_IMAGE_LAYOUT_GENERAL },
            VkDescriptorImageInfo{ sampler_, current.image.view, VK_IMAGE_LAYOUT_GENERAL },
        };
        // Member scratch: this runs every frame and must not allocate once warm.
        std::vector<VkWriteDescriptorSet>& writes = setWrites_;
        writes.clear();
        writes.reserve(18u + current.levelViews.size() * 2u);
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
        for (uint32_t pass = 0; pass < 2u; ++pass) {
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
        }
        // Pyramid build: level 0 reads the scene depth, level n reads the
        // pyramid itself (level n - 1) and writes level n.
        std::vector<VkDescriptorImageInfo>& levelImages = setLevelImages_;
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
                        for (uint32_t list = 2u; list < set.listCount; list += ClassCount)
                            software +=
                                last[ShadowHeaderWords + set.listCount * 2u + list * 3u];
                    }
                    set.statistics.peakSelectedClusters =
                        (std::max)(set.statistics.peakSelectedClusters, last[1]);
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
        for (VkPipeline& pipeline : shadowPipelines_) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        for (VkPipeline& pipeline : probePipelines_) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
        }
        context_->allocator.destroy(pixels_);
        pixels_ = {};
        pixelsExtent_ = {};
        for (VkPipeline* pipeline : { &selectPipeline_, &finalizePipeline_,
                 &softwarePipeline_, &mergePipeline_,
                 &reselectPipeline_, &pyramidPipeline_, &seedPipeline_,
                 &traversePipelines_[0], &traversePipelines_[1], &shadowSelectPipeline_,
                 &shadowFinalizePipeline_, &shadowSoftwarePipeline_, &shadowMergePipeline_ }) {
            if (*pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, *pipeline, nullptr);
            *pipeline = VK_NULL_HANDLE;
        }
        if (sampler_ != VK_NULL_HANDLE) vkDestroySampler(device, sampler_, nullptr);
        for (VkPipelineLayout* layout : { &layout_, &pyramidLayout_, &shadowLayout_,
                 &probeLayout_ }) {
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

    std::span<const uint32_t> VulkanClusterGeometryFeature::plan(uint32_t frame,
        const OpaqueSubmission& submission, const VulkanIndirectScene& scene,
        VkDescriptorSet globalSet, VkExtent2D extent) {
        plannedFrame_ = UINT32_MAX;
        itemCount_ = 0;
        totalChunks_ = 0;
        classMask_ = 0;
        if (!settings_.enabled || layout_ == VK_NULL_HANDLE) return submission.order;
        ++serial_;

        // The slot's counters are two frames old and its fence has retired:
        // read them for the statistics, then reset them for this frame.
        Counters* const counters = static_cast<Counters*>(counters_[frame].mapped);
        for (uint32_t list = 0; list < ListCount; ++list) {
            statistics_.visibleClusters[list] = counters->visible[list];
            statistics_.overflowClusters[list] = counters->overflow[list];
            counters->visible[list] = 0;
            counters->overflow[list] = 0;
            counters->drawArguments[list * 3u] = 0;
            counters->drawArguments[list * 3u + 1u] = 1;
            counters->drawArguments[list * 3u + 2u] = 1;
        }
        statistics_.selectedClusters = counters->selected;
        statistics_.retestedClusters = counters->retest;
        statistics_.occludedClusters = counters->occluded;
        statistics_.testedClusters = counters->tested;
        statistics_.visitedNodes = counters->visitedNodes;
        statistics_.queueOverflow = counters->queueOverflow;
        statistics_.backfaceClusters = counters->backface;
        for (uint32_t pass = 0; pass < 2u; ++pass) {
            statistics_.softwareClusters[pass] = counters->softwareCount[pass];
            statistics_.softwareOverflow[pass] = counters->softwareOverflow[pass];
            counters->softwareCount[pass] = 0;
            counters->softwareOverflow[pass] = 0;
            counters->softwareDispatch[pass * 3u] = 0;
            counters->softwareDispatch[pass * 3u + 1u] = 1;
            counters->softwareDispatch[pass * 3u + 2u] = 1;
        }
        counters->backface = 0;
        counters->tested = 0;
        counters->visitedNodes = 0;
        counters->queueOverflow = 0;
        counters->queueCount[0] = counters->queueCount[1] = 0;
        counters->traverseDispatch[0] = 0;
        counters->traverseDispatch[1] = counters->traverseDispatch[2] = 1;
        counters->selected = 0;
        counters->retest = 0;
        counters->occluded = 0;
        counters->lateDispatch[0] = 0;
        counters->lateDispatch[1] = counters->lateDispatch[2] = 1;

        const uint32_t primitiveCount = scene.published.primitives;
        const uint32_t geometryCount = scene.published.geometries;
        Item* const items = static_cast<Item*>(items_[frame].mapped);
        indexedOrder_.clear();
        uint32_t resolvedHandle = UINT32_MAX;
        VulkanGeometryClusterAddress resolved{};
        uint64_t candidateClusters = 0;
        for (const uint32_t entry : submission.order) {
            if (!settings_.clusters || OpaqueSubmission::isDirect(entry) ||
                    entry >= primitiveCount) {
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

        // This frame builds into the pyramid the last frame did not; the
        // other one is the history when it was built last frame for the same
        // view (no cut since).
        ensurePyramids(extent);
        ensurePixels(extent);
        currentPyramid_ ^= 1u;
        const bool latePasses = reselectPass_.isValid() && lateRasterPass_.isValid() &&
            depth_.isValid();
        occlusionThisFrame_ = settings_.occlusion && itemCount_ != 0 && latePasses;
        // M8.5b: the indexed culler's occlusion needs the pyramid too.
        pyramidThisFrame_ = latePasses && (occlusionThisFrame_ || settings_.indexedOcclusion);
        pyramidHistoryValid_ = pyramidThisFrame_ && turnsSinceCut_ != 0u &&
            pyramids_[currentPyramid_ ^ 1u].builtSerial + 1u == serial_;
        historyValid_ = occlusionThisFrame_ && pyramidHistoryValid_;
        writeSets(frame);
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
            .mode = 0,
            // The reference selection (traversal off) also skips the
            // back-face cone test, so on-versus-off checks both shortcuts.
            .occlusion = (occlusionThisFrame_ ? 1u : 0u) | (historyValid_ ? 2u : 0u) |
                (settings_.traversal ? 4u : 0u) | (softwareActive_ ? 8u : 0u),
            .softwareCapacity = softwareCapacity_,
            .softwarePixels = settings_.softwareTrianglePixels,
            .viewportWidth = extent_.width,
        };
    }

    bool VulkanClusterGeometryFeature::selectActive(void* owner,
        const VulkanFrameRecordContext& frame) {
        const auto& self = *static_cast<const VulkanClusterGeometryFeature*>(owner);
        return self.plannedFrame_ == frame.frameIndex && self.itemCount_ != 0;
    }

    bool VulkanClusterGeometryFeature::lateActive(void* owner,
        const VulkanFrameRecordContext& frame) {
        const auto& self = *static_cast<const VulkanClusterGeometryFeature*>(owner);
        return self.plannedFrame_ == frame.frameIndex && self.pyramidThisFrame_;
    }

    void VulkanClusterGeometryFeature::executeSelect(void* owner, VulkanPassContext& context) {
        static_cast<VulkanClusterGeometryFeature*>(owner)->recordSelect(
            context.commandBuffer, context.frame.frameIndex);
    }

    void VulkanClusterGeometryFeature::executeReselect(void* owner,
        VulkanPassContext& context) {
        static_cast<VulkanClusterGeometryFeature*>(owner)->recordReselect(
            context.commandBuffer, context.frame.frameIndex);
    }

    void VulkanClusterGeometryFeature::executeLateRaster(void* owner,
        VulkanPassContext& context) {
        auto& self = *static_cast<VulkanClusterGeometryFeature*>(owner);
        VulkanRenderingOverrides rendering{};
        rendering.renderArea = { { 0, 0 }, self.extent_ };
        context.beginRendering(rendering);
        const VkViewport viewport{ 0.0f, 0.0f, static_cast<float>(self.extent_.width),
            static_cast<float>(self.extent_.height), 0.0f, 1.0f };
        vkCmdSetViewport(context.commandBuffer, 0, 1, &viewport);
        vkCmdSetScissor(context.commandBuffer, 0, 1, &rendering.renderArea);
        if (self.itemCount_ != 0 && self.occlusionThisFrame_)
            self.recordLists(context.commandBuffer, context.frame.frameIndex, ClassCount);
        // M8.5b: the indexed bins the retest found visible.
        if (self.indexedLateHooks_.draw != nullptr)
            self.indexedLateHooks_.draw(self.indexedLateHooks_.owner, context.commandBuffer,
                context.frame.frameIndex);
        context.endRendering();
    }

    namespace {

        VkBufferMemoryBarrier bufferBarrier(const VulkanBufferResource& buffer,
            VkAccessFlags source, VkAccessFlags destination) {
            VkBufferMemoryBarrier barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
            barrier.srcAccessMask = source;
            barrier.dstAccessMask = destination;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = buffer.buffer;
            barrier.size = VK_WHOLE_SIZE;
            return barrier;
        }

        constexpr VkAccessFlags kShaderReadWrite =
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

    } // namespace

    void VulkanClusterGeometryFeature::bindCompute(VkCommandBuffer cmd, uint32_t frame,
        VkDescriptorSet set) {
        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0u, 1u,
            &globalSet_, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 5u, 1u,
            &set, 0u, nullptr);
    }

    // A pyramid that was never built is still bound (and not read): give it
    // its layout.
    void VulkanClusterGeometryFeature::ensurePyramidLayouts(VkCommandBuffer cmd) {
        for (Pyramid& pyramid : pyramids_) {
            if (pyramid.general || pyramid.image.image == VK_NULL_HANDLE) continue;
            VkImageMemoryBarrier image{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            image.image = pyramid.image.image;
            image.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u,
                static_cast<uint32_t>(pyramid.levelViews.size()), 0u, 1u };
            image.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            image.dstAccessMask = kShaderReadWrite;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
            pyramid.general = true;
        }
    }

    VulkanClusterGeometryFeature::IndexedOcclusion
    VulkanClusterGeometryFeature::indexedOcclusion(uint32_t frame) const noexcept {
        if (plannedFrame_ != frame || !settings_.indexedOcclusion) return {};
        return {
            .previous = pyramids_[currentPyramid_ ^ 1u].image.view,
            .current = pyramids_[currentPyramid_].image.view,
            .sampler = sampler_,
            .active = pyramidThisFrame_,
            .historyValid = pyramidHistoryValid_,
        };
    }

    void VulkanClusterGeometryFeature::recordSelect(VkCommandBuffer cmd, uint32_t frame) {
        // Host writes (work items, reset counters) before the compute reads.
        const std::array hostBarriers{
            bufferBarrier(items_[frame], VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(counters_[frame], VK_ACCESS_HOST_WRITE_BIT, kShaderReadWrite),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
            static_cast<uint32_t>(hostBarriers.size()), hostBarriers.data(), 0, nullptr);

        ensurePyramidLayouts(cmd);

        if (softwareActive_ && (pixelsFresh_ || pixelsUnmerged_ != 0u)) {
            // The merge draws empty what they read; fill only a new buffer or
            // one a pass rasterized into without its merge following.
            pixelsFresh_ = false;
            pixelsUnmerged_ = 0u;
            VkBufferMemoryBarrier clear = bufferBarrier(pixels_, VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &clear, 0, nullptr);
            vkCmdFillBuffer(cmd, pixels_.buffer, 0, VK_WHOLE_SIZE, 0xFFFFFFFFu);
            clear = bufferBarrier(pixels_, VK_ACCESS_TRANSFER_WRITE_BIT, kShaderReadWrite);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &clear, 0, nullptr);
        }

        bindCompute(cmd, frame, sets_[frame]);
        Parameters push = parameters(0);
        const VkBufferMemoryBarrier countersReady = bufferBarrier(counters_[frame],
            VK_ACCESS_SHADER_WRITE_BIT, kShaderReadWrite);
        const auto syncCounters = [&] {
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &countersReady,
                0, nullptr);
        };
        if (settings_.traversal) {
            // Walk each primitive's hierarchy: seed the roots, then a fixed
            // number of steps, each sized on the GPU from the queue the
            // previous step filled.
            push.totalChunks = settings_.queueCapacity;
            vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seedPipeline_);
            vkCmdDispatch(cmd, (itemCount_ + 63u) / 64u, 1u, 1u);
            for (uint32_t step = 0; step < TraversalSteps; ++step) {
                const uint32_t input = step & 1u;
                const std::array stepBarriers{
                    countersReady,
                    bufferBarrier(queues_[frame][input], VK_ACCESS_SHADER_WRITE_BIT,
                        VK_ACCESS_SHADER_READ_BIT),
                    bufferBarrier(queues_[frame][input ^ 1u], VK_ACCESS_SHADER_READ_BIT,
                        VK_ACCESS_SHADER_WRITE_BIT),
                };
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                    static_cast<uint32_t>(stepBarriers.size()), stepBarriers.data(),
                    0, nullptr);
                push.mode = 2u;
                push.classIndex = input;
                vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, finalizePipeline_);
                vkCmdDispatch(cmd, 1u, 1u, 1u);
                const VkBufferMemoryBarrier dispatchReady = bufferBarrier(counters_[frame],
                    VK_ACCESS_SHADER_WRITE_BIT,
                    kShaderReadWrite | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                    0, 0, nullptr, 1, &dispatchReady, 0, nullptr);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                    traversePipelines_[input]);
                vkCmdDispatchIndirect(cmd, counters_[frame].buffer,
                    offsetof(Counters, traverseDispatch));
            }
            push = parameters(0);
            vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
        } else {
            vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, selectPipeline_);
            vkCmdDispatch(cmd, (std::min)(totalChunks_, kDispatchWidth),
                (totalChunks_ + kDispatchWidth - 1u) / kDispatchWidth, 1u);
        }
        syncCounters();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, finalizePipeline_);
        vkCmdDispatch(cmd, 1u, 1u, 1u);

        // The mesh stage reads the visible lists, the draws read their
        // arguments, and the late pass reads the retest list and the counters
        // (the executor also orders the declared arguments buffer).
        const std::array drawBarriers{
            bufferBarrier(visible_[frame], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(retest_[frame], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(counters_[frame], VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT | kShaderReadWrite),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, static_cast<uint32_t>(drawBarriers.size()),
            drawBarriers.data(), 0, nullptr);
        if (softwareActive_) recordSoftwareRaster(cmd, frame, 0u);
    }

    // M8.6: the pass's software clusters into the per-pixel buffer, then the
    // buffer readable by the merge draw. The compute pipeline layout's sets
    // are bound by the caller's selection.
    void VulkanClusterGeometryFeature::recordSoftwareRaster(VkCommandBuffer cmd,
        uint32_t frame, uint32_t pass) {
        // No tile marked yet for this pass (the earlier pass's merge is done).
        const VkBufferMemoryBarrier toMarks = bufferBarrier(pixels_, kShaderReadWrite,
            VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &toMarks, 0, nullptr);
        vkCmdFillBuffer(cmd, pixels_.buffer,
            static_cast<VkDeviceSize>(pixelsExtent_.width) * pixelsExtent_.height *
                sizeof(uint64_t),
            tileMarkBytes(pixelsExtent_.width, pixelsExtent_.height), 0u);
        const std::array before{
            bufferBarrier(software_[frame], VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(pixels_, VK_ACCESS_TRANSFER_WRITE_BIT, kShaderReadWrite),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, static_cast<uint32_t>(before.size()), before.data(), 0, nullptr);
        const Parameters push = parameters(pass);
        vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, softwarePipeline_);
        vkCmdDispatchIndirect(cmd, counters_[frame].buffer,
            offsetof(Counters, softwareDispatch) + pass * 3u * sizeof(uint32_t));
        pixelsUnmerged_ |= 1u << pass;
        const VkBufferMemoryBarrier after = bufferBarrier(pixels_, kShaderReadWrite,
            kShaderReadWrite);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
            0, 0, nullptr, 1, &after, 0, nullptr);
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

    // After the first raster pass: builds this frame's pyramid from its depth
    // (the executor has made the depth readable), then retests the clusters
    // the first pass found occluded and writes the late draws' arguments.
    void VulkanClusterGeometryFeature::recordReselect(VkCommandBuffer cmd, uint32_t frame) {
        // (The select pass is skipped on frames without cluster work.)
        ensurePyramidLayouts(cmd);
        Pyramid& pyramid = pyramids_[currentPyramid_];
        const uint32_t levels = static_cast<uint32_t>(pyramid.levelViews.size());
        VkImageMemoryBarrier image{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        image.image = pyramid.image.image;
        image.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, levels, 0u, 1u };
        // The previous contents are replaced whole; GENERAL from here on.
        image.oldLayout = image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        image.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        image.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pyramidPipeline_);
        VkExtent2D source = extent_;
        VkExtent2D destination = pyramid.extent;
        for (uint32_t level = 0; level < levels; ++level) {
            const PyramidParameters push{
                .sourceSize = { static_cast<int32_t>(source.width),
                    static_cast<int32_t>(source.height) },
                .destinationSize = { static_cast<int32_t>(destination.width),
                    static_cast<int32_t>(destination.height) },
                .sourceLevel = level == 0u ? 0 : static_cast<int32_t>(level - 1u),
            };
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pyramidLayout_, 0u,
                1u, &pyramidSets_[frame][level], 0u, nullptr);
            vkCmdPushConstants(cmd, pyramidLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0u,
                sizeof(push), &push);
            vkCmdDispatch(cmd, (destination.width + 7u) / 8u, (destination.height + 7u) / 8u,
                1u);
            // The level just written is the next level's source.
            image.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, 1u, 0u, 1u };
            image.oldLayout = image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            image.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            image.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
            source = destination;
            destination = { (std::max)(1u, destination.width >> 1u),
                (std::max)(1u, destination.height >> 1u) };
        }
        pyramid.builtSerial = serial_;

        // M8.5b: the indexed culler retests against the pyramid just built.
        if (indexedLateHooks_.compact != nullptr)
            indexedLateHooks_.compact(indexedLateHooks_.owner, cmd, frame);
        // The cluster retest: only with cluster work this frame.
        if (itemCount_ == 0 || !occlusionThisFrame_) return;

        bindCompute(cmd, frame, lateSets_[frame]);
        Parameters push = parameters(0);
        vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, reselectPipeline_);
        vkCmdDispatchIndirect(cmd, counters_[frame].buffer, offsetof(Counters, lateDispatch));

        const VkBufferMemoryBarrier countersReady = bufferBarrier(counters_[frame],
            VK_ACCESS_SHADER_WRITE_BIT, kShaderReadWrite);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &countersReady, 0, nullptr);
        push.mode = 1u;
        vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, finalizePipeline_);
        vkCmdDispatch(cmd, 1u, 1u, 1u);

        const std::array drawBarriers{
            bufferBarrier(visible_[frame], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(counters_[frame], VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, static_cast<uint32_t>(drawBarriers.size()),
            drawBarriers.data(), 0, nullptr);
        if (softwareActive_) recordSoftwareRaster(cmd, frame, 1u);
    }

    void VulkanClusterGeometryFeature::recordRaster(VkCommandBuffer cmd, uint32_t frame) {
        if (plannedFrame_ != frame || itemCount_ == 0) return;
        recordLists(cmd, frame, 0u);
    }

    void VulkanClusterGeometryFeature::recordLists(VkCommandBuffer cmd, uint32_t frame,
        uint32_t firstList) {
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
            const uint32_t list = firstList + classIndex;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                rasterPipelines_[classIndex]);
            const Parameters push = parameters(list);
            vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
            drawMeshTasksIndirect_(cmd, counters_[frame].buffer,
                offsetof(Counters, drawArguments) + list * 3u * sizeof(uint32_t),
                1u, 3u * sizeof(uint32_t));
        }
        // M8.6: merge what the compute rasterizer drew for this pass (opaque
        // classes only) under the same depth test.
        if (softwareActive_ && (classMask_ & 0b0101u) != 0u) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mergePipeline_);
            const uint32_t pass = firstList == 0u ? 0u : 1u;
            const Parameters push = parameters(pass);
            vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
            // No vertices when the pass's software list is empty (and then
            // the compute rasterizer wrote nothing that needs emptying).
            vkCmdDrawIndirect(cmd, counters_[frame].buffer,
                offsetof(Counters, mergeDraw) + pass * 4u * sizeof(uint32_t), 1u,
                4u * sizeof(uint32_t));
            pixelsUnmerged_ &= ~(1u << pass);
        }
    }

    void VulkanClusterGeometryFeature::recordShadowSelect(ShadowSetKind kind,
        VkCommandBuffer cmd, uint32_t frame) {
        if (!shadowWork(kind, frame)) return;
        const ShadowSet& set = shadowSets_[static_cast<uint32_t>(kind)];
        const std::array hostBarriers{
            bufferBarrier(set.items[frame], VK_ACCESS_HOST_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(set.counters[frame], VK_ACCESS_HOST_WRITE_BIT, kShaderReadWrite),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
            static_cast<uint32_t>(hostBarriers.size()), hostBarriers.data(), 0, nullptr);

        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowLayout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowLayout_, 5u, 1u,
            &set.sets[frame], 0u, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowSelectPipeline_);
        ShadowParameters push{};
        for (uint32_t view = 0; view < set.views.size(); ++view) {
            push = shadowParameters(set, view, 0);
            vkCmdPushConstants(cmd, shadowLayout_, kFeatureStages, 0u, sizeof(push), &push);
            vkCmdDispatch(cmd, (std::min)(set.chunks, kDispatchWidth),
                (set.chunks + kDispatchWidth - 1u) / kDispatchWidth, 1u);
        }
        const VkBufferMemoryBarrier countersReady = bufferBarrier(set.counters[frame],
            VK_ACCESS_SHADER_WRITE_BIT, kShaderReadWrite);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &countersReady, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowFinalizePipeline_);
        vkCmdDispatch(cmd, 1u, 1u, 1u);
        const std::array drawBarriers{
            bufferBarrier(set.visible[frame], VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(set.counters[frame], VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT),
        };
        // The software rasterizer reads its list and its dispatch size too.
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                (set.software ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : 0u),
            0, 0, nullptr, static_cast<uint32_t>(drawBarriers.size()),
            drawBarriers.data(), 0, nullptr);
    }

    void VulkanClusterGeometryFeature::recordShadowSoftware(ShadowSetKind kind,
        VkCommandBuffer cmd, uint32_t frame, uint32_t key, float depthBiasConstant,
        float depthBiasSlope) {
        if (!shadowWork(kind, frame)) return;
        ShadowSet& set = shadowSets_[static_cast<uint32_t>(kind)];
        if (!set.software || (set.classMask & 1u) == 0u) return;
        uint32_t view = 0;
        while (view < set.views.size() && set.views[view].key != key) ++view;
        if (view == set.views.size()) return;
        // The view's merge empties the texels it reads; fill only a new
        // buffer or one whose last view was rasterized and never merged.
        // The tile marks (after the texel words) start empty for every view.
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(set.texelResolution) *
            set.texelResolution * sizeof(uint32_t);
        const VkBufferMemoryBarrier toFill = bufferBarrier(set.texels,
            kShaderReadWrite, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &toFill, 0, nullptr);
        if (set.texelsStale)
            vkCmdFillBuffer(cmd, set.texels.buffer, 0, bytes, 0xFFFFFFFFu);
        vkCmdFillBuffer(cmd, set.texels.buffer, bytes,
            tileMarkBytes(set.texelResolution, set.texelResolution), 0u);
        const VkBufferMemoryBarrier toRaster = bufferBarrier(set.texels,
            VK_ACCESS_TRANSFER_WRITE_BIT, kShaderReadWrite);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &toRaster, 0, nullptr);
        set.texelsStale = true;

        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowLayout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowLayout_, 5u, 1u,
            &set.sets[frame], 0u, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowSoftwarePipeline_);
        ShadowParameters push = shadowParameters(set, view, 2u);
        push.viewPositionScale[0] = depthBiasConstant;
        push.viewPositionScale[1] = depthBiasSlope;
        vkCmdPushConstants(cmd, shadowLayout_, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdDispatchIndirect(cmd, set.counters[frame].buffer,
            (ShadowHeaderWords + set.listCount * 2u + (view * ClassCount + 2u) * 3u) *
                sizeof(uint32_t));
        const VkBufferMemoryBarrier toMerge = bufferBarrier(set.texels,
            kShaderReadWrite, kShaderReadWrite);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
            0, 0, nullptr, 1, &toMerge, 0, nullptr);
    }

    // The capture's pipelines (VulkanReflectionProbeCapturePass) with a mesh
    // stage: same targets, depth test and face culling, same fragment stage.
    void VulkanClusterGeometryFeature::createProbeCasters(
        std::span<const VkDescriptorSetLayout, 4> captureSetLayouts) {
        if (!shadowCastersEnabled() || probeLayout_ != VK_NULL_HANDLE) return;
        const VulkanFeatureContext& context = *context_;
        const std::array setLayouts{ captureSetLayouts[0], captureSetLayouts[1],
            captureSetLayouts[2], captureSetLayouts[3],
            context.meshLayouts.getGpuSceneSetLayout(), setLayout_ };
        const VkPushConstantRange push{ kFeatureStages, 0, sizeof(ShadowParameters) };
        VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
        layoutInfo.pSetLayouts = setLayouts.data();
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &push;
        require(vkCreatePipelineLayout(context.device, &layoutInfo, nullptr, &probeLayout_),
            "probe caster pipeline layout creation failed");
        const VkShaderModule mesh = loadShader("assets/shaders/vgeo_probe_raster_mesh.spv");
        const VkShaderModule fragment =
            loadShader("assets/shaders/reflection_probe_capture_frag.spv");
        const auto destroyModules = [&] {
            vkDestroyShaderModule(context.device, mesh, nullptr);
            vkDestroyShaderModule(context.device, fragment, nullptr);
        };
        try {
            const std::array<VkPipelineShaderStageCreateInfo, 2> stages{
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
            VkPipelineRasterizationStateCreateInfo raster{
                VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
            raster.polygonMode = VK_POLYGON_MODE_FILL;
            raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            raster.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo multisample{
                VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo depth{
                VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
            depth.depthTestEnable = VK_TRUE;
            depth.depthWriteEnable = VK_TRUE;
            depth.depthCompareOp = VK_COMPARE_OP_LESS;
            const VkPipelineColorBlendAttachmentState attachment{ VK_FALSE,
                VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
                VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
                VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT };
            VkPipelineColorBlendStateCreateInfo blend{
                VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            blend.attachmentCount = 1;
            blend.pAttachments = &attachment;
            const std::array dynamicStates{ VK_DYNAMIC_STATE_VIEWPORT,
                VK_DYNAMIC_STATE_SCISSOR };
            VkPipelineDynamicStateCreateInfo dynamic{
                VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            dynamic.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
            dynamic.pDynamicStates = dynamicStates.data();
            const VkFormat colorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
            VkPipelineRenderingCreateInfo rendering{
                VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachmentFormats = &colorFormat;
            rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
            VkGraphicsPipelineCreateInfo info{
                VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
            info.pNext = &rendering;
            info.stageCount = static_cast<uint32_t>(stages.size());
            info.pStages = stages.data();
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &multisample;
            info.pDepthStencilState = &depth;
            info.pColorBlendState = &blend;
            info.pDynamicState = &dynamic;
            info.layout = probeLayout_;
            // The fragment stage clips alpha-masked materials itself, so the
            // masked classes share the opaque ones' pipelines' state.
            for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
                raster.cullMode = (classIndex & 2u) != 0u ? VK_CULL_MODE_NONE
                    : VK_CULL_MODE_BACK_BIT;
                require(vkCreateGraphicsPipelines(context.device, context.pipelineCache, 1,
                    &info, nullptr, &probePipelines_[classIndex]),
                    "probe caster mesh pipeline creation failed");
            }
        } catch (...) {
            destroyModules();
            throw;
        }
        destroyModules();
    }

    void VulkanClusterGeometryFeature::recordProbeView(VkCommandBuffer cmd, uint32_t frame,
        uint32_t key) {
        if (!shadowWork(ShadowSetKind::Probe, frame)) return;
        const ShadowSet& set = shadowSets_[static_cast<uint32_t>(ShadowSetKind::Probe)];
        uint32_t view = 0;
        while (view < set.views.size() && set.views[view].key != key) ++view;
        if (view == set.views.size()) return;
        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, probeLayout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, probeLayout_, 5u, 1u,
            &set.sets[frame], 0u, nullptr);
        for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
            if ((set.classMask & (1u << classIndex)) == 0u) continue;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                probePipelines_[classIndex]);
            const ShadowParameters push = shadowParameters(set, view, classIndex);
            vkCmdPushConstants(cmd, probeLayout_, kFeatureStages, 0u, sizeof(push), &push);
            drawMeshTasksIndirect_(cmd, set.counters[frame].buffer,
                (ShadowHeaderWords + set.listCount * 2u +
                    (view * ClassCount + classIndex) * 3u) * sizeof(uint32_t),
                1u, 3u * sizeof(uint32_t));
        }
    }

    void VulkanClusterGeometryFeature::recordShadowView(ShadowSetKind kind,
        VkCommandBuffer cmd, uint32_t frame, uint32_t key) {
        if (!shadowWork(kind, frame)) return;
        ShadowSet& set = shadowSets_[static_cast<uint32_t>(kind)];
        uint32_t view = 0;
        while (view < set.views.size() && set.views[view].key != key) ++view;
        if (view == set.views.size()) return;
        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        if ((set.classMask & 0b1010u) != 0u)
            context_->resources.bindMaterialDescriptors(cmd, frame, shadowLayout_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowLayout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowLayout_, 5u, 1u,
            &set.sets[frame], 0u, nullptr);
        for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
            if ((set.classMask & (1u << classIndex)) == 0u) continue;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                shadowPipelines_[classIndex]);
            const ShadowParameters push = shadowParameters(set, view, classIndex);
            vkCmdPushConstants(cmd, shadowLayout_, kFeatureStages, 0u, sizeof(push), &push);
            drawMeshTasksIndirect_(cmd, set.counters[frame].buffer,
                (ShadowHeaderWords + set.listCount * 2u +
                    (view * ClassCount + classIndex) * 3u) * sizeof(uint32_t),
                1u, 3u * sizeof(uint32_t));
        }
        // M8.7 candidate: the view's software-rasterized casters, under the
        // same depth test (recordShadowSoftware filled the texel buffer).
        if (set.software && (set.classMask & 1u) != 0u) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowMergePipeline_);
            const ShadowParameters push = shadowParameters(set, view, 2u);
            vkCmdPushConstants(cmd, shadowLayout_, kFeatureStages, 0u, sizeof(push), &push);
            // No vertices when the view's software list is empty.
            vkCmdDrawIndirect(cmd, set.counters[frame].buffer,
                (ShadowHeaderWords + set.listCount * 5u + view * 4u) * sizeof(uint32_t),
                1u, 4u * sizeof(uint32_t));
            set.texelsStale = false;
        }
    }

} // namespace Iridium
