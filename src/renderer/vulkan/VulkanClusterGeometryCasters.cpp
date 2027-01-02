#include "renderer/vulkan/VulkanClusterGeometryFeature.h"

#include "renderer/vulkan/DescriptorAllocator.h"
#include "renderer/vulkan/VkContext.h"
#include "renderer/vulkan/VulkanClusterGeometryShared.h"
#include "renderer/vulkan/VulkanFrameScheduler.h"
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

// M8.7: cluster shadow casters and reflection-probe capture casters.

namespace Iridium {

    using namespace ClusterGeometryDetail;

    VkPipeline VulkanClusterGeometryFeature::createShadowPipeline(VkShaderModule mesh,
        VkShaderModule fragment, bool twoSided, bool counterClockwiseFront,
        bool merge, VkPipelineLayout layout) const {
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
        // As the indexed shadow pipelines (dynamic depth bias, depth
        // LessOrEqual, back faces culled unless two-sided; clockwise front
        // faces, counter-clockwise for point-light faces). M8 drew every
        // cluster caster two-sided because one-sided draws left lit patches
        // under Intel Sponza's vaults; the cause was simplified triangles
        // facing against the surface, repaired in the cook since M8b.1
        // (ModelClusterBuildSettings::orientToSource).
        VkPipelineRasterizationStateCreateInfo raster{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = twoSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
        raster.frontFace = counterClockwiseFront ? VK_FRONT_FACE_COUNTER_CLOCKWISE
            : VK_FRONT_FACE_CLOCKWISE;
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
        info.layout = layout != VK_NULL_HANDLE ? layout : shadowLayout_;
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
        shadowSeedPipeline_ =
            createComputePipeline("assets/shaders/vgeo_shadow_seed_comp.spv", shadowLayout_);
        shadowTraversePipelines_[0] = createComputePipeline(
            "assets/shaders/vgeo_shadow_traverse_comp.spv", shadowLayout_);
        shadowTraversePipelines_[1] = createComputePipeline(
            "assets/shaders/vgeo_shadow_traverse_odd_comp.spv", shadowLayout_);
        const VkShaderModule mesh = loadShader("assets/shaders/vgeo_shadow_raster_mesh.spv");
        const VkShaderModule opaque =
            loadShader("assets/shaders/vgeo_shadow_raster_opaque_mesh.spv");
        const VkShaderModule masked = loadShader("assets/shaders/vgeo_shadow_mask_frag.spv");
        try {
            for (uint32_t front = 0; front < 2u; ++front) {
                for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
                    // The two-sided classes need one pipeline, not two.
                    if (front == 1u && (classIndex & 2u) != 0u) {
                        shadowPipelines_[1][classIndex] = shadowPipelines_[0][classIndex];
                        continue;
                    }
                    // Opaque casters: no fragment stage, positions only.
                    shadowPipelines_[front][classIndex] = createShadowPipeline(
                        (classIndex & 1u) != 0u ? mesh : opaque,
                        (classIndex & 1u) != 0u ? masked : VK_NULL_HANDLE,
                        (classIndex & 2u) != 0u, front == 1u);
                }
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
        if (settings_.shadowSoftwareRaster && context.vk.hasFragmentStores()) {
            shadowSoftwarePipeline_ = createComputePipeline(
                "assets/shaders/vgeo_shadow_swraster_comp.spv", shadowLayout_);
            const VkShaderModule vertex =
                loadShader("assets/shaders/vgeo_shadow_merge_vert.spv");
            const VkShaderModule merge = loadShader("assets/shaders/vgeo_shadow_merge_frag.spv");
            try {
                shadowMergePipeline_ = createShadowPipeline(vertex, merge, true, false, true);
            } catch (...) {
                vkDestroyShaderModule(context.device, vertex, nullptr);
                vkDestroyShaderModule(context.device, merge, nullptr);
                throw;
            }
            vkDestroyShaderModule(context.device, vertex, nullptr);
            vkDestroyShaderModule(context.device, merge, nullptr);
        }

        const uint32_t listCapacities[ShadowSetCount]{ settings_.shadowListCapacity,
            8192u, 4096u, 16384u, settings_.shadowListCapacity };
        for (uint32_t kind = 0; kind < ShadowSetCount; ++kind) {
            ShadowSet& set = shadowSets_[kind];
            set.viewCapacity = shadowViewCapacity(static_cast<ShadowSetKind>(kind));
            set.listCapacity = (std::min)(listCapacities[kind],
                context.vk.maxMeshWorkGroupCount());
            // The Virtual set's lists are per class, shared by every level: one
            // view's worth (the fifth, the software list, stays empty).
            set.listCount = static_cast<ShadowSetKind>(kind) == ShadowSetKind::Virtual
                ? ShadowViewLists : set.viewCapacity * ShadowViewLists;
        }
    }

    // A set's buffers are created the first time its owner has cluster
    // casters (a scene without spot or point lights never pays for theirs).
    void VulkanClusterGeometryFeature::ensureShadowSet(ShadowSet& set, ShadowSetKind kind,
        uint32_t softwareResolution) {
        if (set.created) return;
        // The set's descriptors name the node queues.
        ensureClusterBuffers();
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
            set.viewRecords[frame] = context.allocator.createBuffer(
                static_cast<VkDeviceSize>(set.viewCapacity) * sizeof(ShadowViewRecord),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostMemory, true,
                ProfileMemoryCategory::GpuScene);
            std::memset(set.counters[frame].mapped, 0, static_cast<size_t>(counterBytes));
            // Binding 3 (the occlusion pyramid) is not used by the caster
            // shaders and stays unwritten. Binding 4 is the set's view records
            // (the main view's retest list there), 5 and 6 the node queues the
            // main view's traversal also uses: each selection runs to its end
            // before the next starts, in one command stream.
            set.sets[frame] = context.descriptors.allocate(setLayout_);
            const std::array<VkDescriptorBufferInfo, 6> buffers{
                VkDescriptorBufferInfo{ set.items[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ set.counters[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ set.visible[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ set.viewRecords[frame].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ queues_[frame][0].buffer, 0, VK_WHOLE_SIZE },
                VkDescriptorBufferInfo{ queues_[frame][1].buffer, 0, VK_WHOLE_SIZE },
            };
            const uint32_t bindings[6]{ 0u, 1u, 2u, 4u, 5u, 6u };
            std::array<VkWriteDescriptorSet, 6> writes{};
            for (uint32_t index = 0; index < writes.size(); ++index) {
                writes[index] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[index].dstSet = set.sets[frame];
                writes[index].dstBinding = bindings[index];
                writes[index].descriptorCount = 1;
                writes[index].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[index].pBufferInfo = &buffers[index];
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
        set.traversalSteps = 0;
        set.classMask = 0;
        set.software = false;
        set.views.clear();
        if (!shadowCastersEnabled() || views.empty() || views.size() > set.viewCapacity)
            return primitives;
        // The Virtual set needs its own pipelines and the hierarchy traversal.
        if (kind == ShadowSetKind::Virtual &&
            (virtualLayout_ == VK_NULL_HANDLE || !settings_.traversal))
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
        set.statistics.testedClusters = counters[ShadowTestedWord];
        set.statistics.selectedClusters = counters[ShadowSelectedWord];
        set.statistics.visitedNodes = counters[ShadowVisitedNodesWord];
        set.statistics.seededPairs = counters[ShadowSeededWord];
        set.statistics.backfaceClusters = counters[ShadowBackfaceWord];
        set.statistics.queueOverflow = counters[ShadowQueueOverflowWord];
        set.statistics.overflowClusters = 0;
        set.statistics.softwareClusters = 0;
        for (uint32_t list = 0; list < set.listCount; ++list) {
            set.statistics.overflowClusters += counters[ShadowHeaderWords + set.listCount + list];
            // The draw word holds the clamped count of the list's previous use.
            if (kind == ShadowSetKind::Directional && set.texels.isValid() &&
                    list % ShadowViewLists == ShadowSoftwareList)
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
            // alpha mode and sidedness are its material's. With one-sided
            // casting off, every shadow caster is in a two-sided class.
            const bool oneSided = kind == ShadowSetKind::Probe || settings_.shadowOneSided;
            uint32_t classIndex =
                ((primitive.state.y & GpuScenePrimitiveAlphaMask) != 0u ? 1u : 0u) |
                ((primitive.state.y & GpuScenePrimitiveTwoSided) != 0u ? 2u : 0u);
            if (const VulkanMaterialPayload* material = context_->resources.materials().get(
                    MaterialHandle{ primitive.binding.z })) {
                classIndex = (material->packed.alphaMode == 1u ? 1u : 0u) |
                    (material->packed.doubleSided != 0u ? 2u : 0u);
            }
            if (!oneSided) classIndex |= 2u;
            items[set.itemCount++] = {
                .primitiveIndex = entry,
                .firstChunk = set.chunks,
                .clusterData = resolved.data,
                .clusterCount = resolved.clusterCount,
                .classIndex = classIndex,
                .pageBase = resolved.pageBase,
                .pageTable = resolved.pageTableId != GeometryClusterNoPageTable
                    ? context_->resources.clusterPagePool().tableAddress(frame,
                        resolved.pageTableId)
                    : resolved.pageTable,
                .flags = resolved.pageTableId != GeometryClusterNoPageTable ? 1u : 0u,
            };
            set.chunks += chunks;
            set.traversalSteps = traversalSteps(set.traversalSteps, resolved.hierarchyDepth);
            // The selection moves a mirrored instance's one-sided clusters to
            // the two-sided class, so that class is drawn too (an empty list
            // costs one empty draw).
            set.classMask |= (1u << classIndex) | (1u << (classIndex | 2u));
        }
        set.views.assign(views.begin(), views.end());
        ShadowViewRecord* const records =
            static_cast<ShadowViewRecord*>(set.viewRecords[frame].mapped);
        for (size_t index = 0; index < set.views.size(); ++index) {
            ShadowView& view = set.views[index];
            if (kind == ShadowSetKind::Point) view.counterClockwiseFront = true;
            ShadowViewRecord& record = records[index];
            std::memcpy(record.worldToClip, view.worldToClip, sizeof(record.worldToClip));
            record.viewPositionScale[0] = view.viewPosition[0];
            record.viewPositionScale[1] = view.viewPosition[1];
            record.viewPositionScale[2] = view.viewPosition[2];
            record.viewPositionScale[3] = view.texelsAtUnitDistance;
            std::memcpy(record.clipRect, view.clipRect, sizeof(record.clipRect));
            record.worldUnitsPerTexel = view.worldUnitsPerTexel;
            // A probe face is a colour view: the main view's cut, in its texels.
            record.errorTexels = view.errorTexels > 0.0f ? view.errorTexels
                : kind == ShadowSetKind::Probe ? settings_.errorPixels
                : settings_.shadowErrorTexels;
            record.excludedInstance = view.excludedInstance;
            record.softwareResolution = set.software ? set.texelResolution : 0u;
            record.softwareTexels = settings_.softwareTrianglePixels;
            // The reference selection (traversal off) also skips the
            // back-face cone test, as the main view's does.
            record.flags = settings_.traversal ? 1u : 0u;
            record.reserved[0] = record.reserved[1] = 0u;
            // VgeoShadowViewPages and the level's map slot.
            if (view.pageSlot != UINT32_MAX) {
                record.flags |= 2u;
                record.reserved[0] = view.pageSlot;
            }
        }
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
        parameters.listBase = view * ShadowViewLists;
        parameters.viewCount = static_cast<uint32_t>(set.views.size());
        parameters.classIndex = classIndex;
        parameters.listCount = set.listCount;
        parameters.viewPositionScale[0] = source.viewPosition[0];
        parameters.viewPositionScale[1] = source.viewPosition[1];
        parameters.viewPositionScale[2] = source.viewPosition[2];
        parameters.viewPositionScale[3] = source.texelsAtUnitDistance;
        return parameters;
    }

    void VulkanClusterGeometryFeature::recordShadowSelect(ShadowSetKind kind,
        VkCommandBuffer cmd, uint32_t frame) {
        if (!shadowWork(kind, frame)) return;
        const ShadowSet& set = shadowSets_[static_cast<uint32_t>(kind)];
        // The Virtual set selects with its own layout and shader builds (the
        // caller bound the virtual shadow state at set 3).
        const bool virtualSet = kind == ShadowSetKind::Virtual;
        const VkPipelineLayout layout = virtualSet ? virtualLayout_ : shadowLayout_;
        const VkPipeline seedPipeline = virtualSet ? virtualSeedPipeline_ : shadowSeedPipeline_;
        const VkPipeline finalizePipeline =
            virtualSet ? virtualFinalizePipeline_ : shadowFinalizePipeline_;
        const std::array<VkPipeline, 2>& traversePipelines =
            virtualSet ? virtualTraversePipelines_ : shadowTraversePipelines_;
        // One range a frame per caster set kind (they share the name).
        const VulkanGpuScope gpuScope(context_->scheduler, "gpu.vgeo.shadow.select");
        const std::array hostBarriers{
            bufferBarrier(set.items[frame], VK_ACCESS_HOST_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT),
            bufferBarrier(set.counters[frame], VK_ACCESS_HOST_WRITE_BIT, kShaderReadWrite),
            bufferBarrier(set.viewRecords[frame], VK_ACCESS_HOST_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT),
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
            static_cast<uint32_t>(hostBarriers.size()), hostBarriers.data(), 0, nullptr);

        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 5u, 1u,
            &set.sets[frame], 0u, nullptr);
        const uint32_t viewCount = static_cast<uint32_t>(set.views.size());
        const VkBufferMemoryBarrier countersReady = bufferBarrier(set.counters[frame],
            VK_ACCESS_SHADER_WRITE_BIT, kShaderReadWrite);
        ShadowParameters push = shadowParameters(set, 0u, 0u);
        if (settings_.traversal) {
            // Every view at once: one thread per (view, caster) seeds the
            // casters in view, then a fixed number of steps walk their
            // hierarchies, each sized on the GPU from the queue the previous
            // step filled (as the main view's selection).
            push.totalChunks = settings_.queueCapacity;
            vkCmdPushConstants(cmd, layout, kFeatureStages, 0u, sizeof(push), &push);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seedPipeline);
            // The queues were last used by another selection.
            const std::array queueBarriers{
                bufferBarrier(queues_[frame][0], kShaderReadWrite, VK_ACCESS_SHADER_WRITE_BIT),
                bufferBarrier(queues_[frame][1], kShaderReadWrite, VK_ACCESS_SHADER_WRITE_BIT),
            };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                static_cast<uint32_t>(queueBarriers.size()), queueBarriers.data(), 0, nullptr);
            vkCmdDispatch(cmd, (set.itemCount + 63u) / 64u, viewCount, 1u);
            for (uint32_t step = 0; step < set.traversalSteps; ++step) {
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
                push.classIndex = input;
                vkCmdPushConstants(cmd, layout, kFeatureStages, 0u, sizeof(push), &push);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                    finalizePipeline);
                vkCmdDispatch(cmd, 1u, 1u, 1u);
                const VkBufferMemoryBarrier dispatchReady = bufferBarrier(
                    set.counters[frame], VK_ACCESS_SHADER_WRITE_BIT,
                    kShaderReadWrite | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                    0, 0, nullptr, 1, &dispatchReady, 0, nullptr);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                    traversePipelines[input]);
                vkCmdDispatchIndirect(cmd, set.counters[frame].buffer,
                    ShadowTraverseDispatchWord * sizeof(uint32_t));
            }
            push = shadowParameters(set, 0u, 0u);
        } else {
            // The reference: every cluster of every caster, view by view.
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, shadowSelectPipeline_);
            for (uint32_t view = 0; view < viewCount; ++view) {
                push = shadowParameters(set, view, 0u);
                vkCmdPushConstants(cmd, layout, kFeatureStages, 0u, sizeof(push),
                    &push);
                vkCmdDispatch(cmd, (std::min)(set.chunks, kDispatchWidth),
                    (set.chunks + kDispatchWidth - 1u) / kDispatchWidth, 1u);
            }
        }
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &countersReady, 0, nullptr);
        // The draw arguments of every list.
        push.classIndex = 2u;
        vkCmdPushConstants(cmd, layout, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, finalizePipeline);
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
        if (!set.software || (set.classMask & 0b0101u) == 0u) return;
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
        ShadowParameters push = shadowParameters(set, view, ShadowSoftwareList);
        push.viewPositionScale[0] = depthBiasConstant;
        push.viewPositionScale[1] = depthBiasSlope;
        vkCmdPushConstants(cmd, shadowLayout_, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdDispatchIndirect(cmd, set.counters[frame].buffer,
            (ShadowHeaderWords + set.listCount * 2u +
                (view * ShadowViewLists + ShadowSoftwareList) * 3u) * sizeof(uint32_t));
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
                    (view * ShadowViewLists + classIndex) * 3u) * sizeof(uint32_t),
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
                shadowPipelines_[set.views[view].counterClockwiseFront ? 1u : 0u][classIndex]);
            const ShadowParameters push = shadowParameters(set, view, classIndex);
            vkCmdPushConstants(cmd, shadowLayout_, kFeatureStages, 0u, sizeof(push), &push);
            drawMeshTasksIndirect_(cmd, set.counters[frame].buffer,
                (ShadowHeaderWords + set.listCount * 2u +
                    (view * ShadowViewLists + classIndex) * 3u) * sizeof(uint32_t),
                1u, 3u * sizeof(uint32_t));
        }
        // M8.7 candidate: the view's software-rasterized casters, under the
        // same depth test (recordShadowSoftware filled the texel buffer).
        if (set.software && (set.classMask & 0b0101u) != 0u) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowMergePipeline_);
            const ShadowParameters push = shadowParameters(set, view, ShadowSoftwareList);
            vkCmdPushConstants(cmd, shadowLayout_, kFeatureStages, 0u, sizeof(push), &push);
            // No vertices when the view's software list is empty.
            vkCmdDrawIndirect(cmd, set.counters[frame].buffer,
                (ShadowHeaderWords + set.listCount * 5u + view * 4u) * sizeof(uint32_t),
                1u, 4u * sizeof(uint32_t));
            set.texelsStale = false;
        }
    }

    void VulkanClusterGeometryFeature::createVirtualShadowCasters(
        VkDescriptorSetLayout virtualShadowSetLayout) {
        if (!shadowCastersEnabled() || !settings_.traversal ||
            virtualShadowSetLayout == VK_NULL_HANDLE || virtualLayout_ != VK_NULL_HANDLE) return;
        const VulkanFeatureContext& context = *context_;
        // As the shadow layout, with the virtual shadow state at the empty set.
        const std::array setLayouts{
            context.meshLayouts.getGlobalSetLayout(),
            context.meshLayouts.getMaterialSetLayout(),
            context.meshLayouts.getSamplerSetLayout(),
            virtualShadowSetLayout,
            context.meshLayouts.getGpuSceneSetLayout(),
            setLayout_,
        };
        const VkPushConstantRange push{ kFeatureStages, 0, sizeof(ShadowParameters) };
        VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
        layoutInfo.pSetLayouts = setLayouts.data();
        layoutInfo.pushConstantRangeCount = 1;
        layoutInfo.pPushConstantRanges = &push;
        require(vkCreatePipelineLayout(context.device, &layoutInfo, nullptr, &virtualLayout_),
            "virtual shadow caster pipeline layout creation failed");
        virtualSeedPipeline_ = createComputePipeline(
            "assets/shaders/vgeo_shadow_seed_virtual_comp.spv", virtualLayout_);
        virtualFinalizePipeline_ = createComputePipeline(
            "assets/shaders/vgeo_shadow_finalize_comp.spv", virtualLayout_);
        virtualTraversePipelines_[0] = createComputePipeline(
            "assets/shaders/vgeo_shadow_traverse_virtual_comp.spv", virtualLayout_);
        virtualTraversePipelines_[1] = createComputePipeline(
            "assets/shaders/vgeo_shadow_traverse_virtual_odd_comp.spv", virtualLayout_);
        const VkShaderModule mesh =
            loadShader("assets/shaders/vgeo_shadow_raster_virtual_mesh.spv");
        const VkShaderModule opaque =
            loadShader("assets/shaders/vgeo_shadow_raster_virtual_opaque_mesh.spv");
        const VkShaderModule masked = loadShader("assets/shaders/vgeo_shadow_mask_frag.spv");
        const auto destroyModules = [&] {
            vkDestroyShaderModule(context.device, mesh, nullptr);
            vkDestroyShaderModule(context.device, opaque, nullptr);
            vkDestroyShaderModule(context.device, masked, nullptr);
        };
        try {
            // Clip levels are orthographic with the cascades' winding: clockwise
            // front faces; the two-sided classes cull nothing.
            for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex)
                virtualPipelines_[classIndex] = createShadowPipeline(
                    (classIndex & 1u) != 0u ? mesh : opaque,
                    (classIndex & 1u) != 0u ? masked : VK_NULL_HANDLE,
                    (classIndex & 2u) != 0u, false, false, virtualLayout_);
        } catch (...) {
            destroyModules();
            throw;
        }
        destroyModules();
    }

    void VulkanClusterGeometryFeature::recordVirtualShadowSelect(VkCommandBuffer cmd,
        uint32_t frame, VkDescriptorSet virtualShadowSet) {
        if (!shadowWork(ShadowSetKind::Virtual, frame)) return;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, virtualLayout_, 3u, 1u,
            &virtualShadowSet, 0u, nullptr);
        recordShadowSelect(ShadowSetKind::Virtual, cmd, frame);
    }

    void VulkanClusterGeometryFeature::recordVirtualShadowDraw(VkCommandBuffer cmd,
        uint32_t frame, VkDescriptorSet virtualShadowSet) {
        if (!shadowWork(ShadowSetKind::Virtual, frame)) return;
        const ShadowSet& set = shadowSets_[static_cast<uint32_t>(ShadowSetKind::Virtual)];
        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        if ((set.classMask & 0b1010u) != 0u)
            context_->resources.bindMaterialDescriptors(cmd, frame, virtualLayout_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, virtualLayout_, 3u, 1u,
            &virtualShadowSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, virtualLayout_, 4u, 1u,
            &gpuSceneSet, 0u, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, virtualLayout_, 5u, 1u,
            &set.sets[frame], 0u, nullptr);
        // One draw per class for every page drawn this frame: the lists hold
        // (caster, page, cluster) entries of all levels.
        for (uint32_t classIndex = 0; classIndex < ClassCount; ++classIndex) {
            if ((set.classMask & (1u << classIndex)) == 0u) continue;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                virtualPipelines_[classIndex]);
            const ShadowParameters push = shadowParameters(set, 0u, classIndex);
            vkCmdPushConstants(cmd, virtualLayout_, kFeatureStages, 0u, sizeof(push), &push);
            drawMeshTasksIndirect_(cmd, set.counters[frame].buffer,
                (ShadowHeaderWords + set.listCount * 2u + classIndex * 3u) * sizeof(uint32_t),
                1u, 3u * sizeof(uint32_t));
        }
    }

} // namespace Iridium
