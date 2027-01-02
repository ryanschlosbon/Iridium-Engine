#include "VulkanVirtualShadowFeature.h"

#include "DescriptorAllocator.h"
#include "VulkanClusterGeometryFeature.h"
#include "VulkanFrameTargets.h"
#include "VulkanGpuSceneState.h"
#include "VkContext.h"
#include "VulkanDirectionalShadowMap.h"
#include "VulkanIndirectCullerShared.h"
#include "VulkanMeshLayouts.h"
#include "VulkanResourceRegistry.h"
#include "VulkanShadowCasters.h"
#include "VulkanVertexUtils.h"
#include "VulkanUploadContext.h"
#include "utils/File.h"
#include "profiling/CpuProfiler.h"
#include "renderer/rhi/VirtualShadowMap.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace Iridium {

    namespace {
        using namespace VirtualShadow;

        constexpr VkAccessFlags kShaderReadWrite =
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

        // vsm_mark.comp's push block.
        struct MarkPush {
            glm::mat4 inverseViewProjection{ 1.0f };
            glm::vec4 cameraPosition{ 0.0f };   // w: the sky's depth value
            uint32_t extent[2]{};
            uint32_t stampFrame = 0;
            uint32_t reserved = 0;
        };
        static_assert(sizeof(MarkPush) == 96);
        // The residency passes' push block: VsmWorkLayout, then the mode.
        struct WorkPush {
            uint32_t layout[WorkLayoutPushWords]{};
            uint32_t mode = 0;
        };
        struct FinalizePush { uint32_t counts, blocks, classes, headerWord; };

        constexpr uint32_t kPushBytes = sizeof(MarkPush);
        // One push range for the compute passes and the raster stages.
        constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_COMPUTE_BIT |
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        constexpr VkDeviceSize kWord = sizeof(uint32_t);
    }

    void VulkanVirtualShadowFeature::configure(const VirtualShadowSettings& settings,
        float directionalMaximumDistanceMeters) noexcept {
        settings_ = sanitised(settings);
        coverageMeters_ = directionalMaximumDistanceMeters;
        settings_.mapSlots = (std::max)(settings_.mapSlots, MaxClipLevels);
        enabled_ = settings_.representation == ShadowRepresentation::VirtualMap;
        layout_ = buildWorkLayout(settings_.poolPages, MaxClipLevels, DirectionalBlocksPerSlot);
        layout_.scanFirstSlot = DirectionalFirstSlot;
    }

    void VulkanVirtualShadowFeature::create(const VulkanFeatureContext& context) {
        context_ = &context;
        nullBuffer_ = context.allocator.createBuffer(256,
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, true,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        std::memset(nullBuffer_.mapped, 0, 256);
        if (!enabled_) return;
        if (!context.vk.hasShaderClipDistance()) {
            // ADR-0022 section 5 places pages with clip distances. Without them the
            // project stays on conventional maps, and says so.
            std::fprintf(stderr, "Virtual shadow maps need shaderClipDistance, which this "
                "device lacks; using conventional shadow maps.\n");
            enabled_ = false;
            return;
        }
        const VkDevice device = context.device;
        const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        const VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        const VkDeviceSize entries =
            static_cast<VkDeviceSize>(settings_.mapSlots) * EntriesPerSlot;
        frameBuffer_ = context.allocator.createBuffer(sizeof(FrameHeader),
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, local, false,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        slots_ = context.allocator.createBuffer(sizeof(SlotRecord) * settings_.mapSlots,
            storage, local, false, ProfileMemoryCategory::VirtualShadowWorkingSet);
        table_ = context.allocator.createBuffer(entries * kWord, storage, local, false,
            ProfileMemoryCategory::VirtualShadowPageTable);
        stamps_ = context.allocator.createBuffer(entries * kWord, storage, local, false,
            ProfileMemoryCategory::VirtualShadowPageTable);
        pages_ = context.allocator.createBuffer(sizeof(PageRecord) * settings_.poolPages,
            storage, local, false, ProfileMemoryCategory::VirtualShadowWorkingSet);
        work_ = context.allocator.createBuffer(layout_.totalWords * kWord,
            storage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, local, false,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        const VkBufferUsageFlags indirect = storage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        candidateBuffer_ = context.allocator.createBuffer(
            sizeof(GpuSceneIndirectCandidate) * CasterCandidateCapacity, storage, local, false,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        casterCounts_ = context.allocator.createBuffer(
            (static_cast<VkDeviceSize>(CasterDirtyCapacity) * CasterBinLimit +
                2u * CasterBinLimit + CasterDirtyCapacity) * kWord, indirect, local, false,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        casterCommands_ = context.allocator.createBuffer(
            sizeof(GpuSceneIndexedIndirectCommand) * CasterCommandCapacity, indirect, local,
            false, ProfileMemoryCategory::VirtualShadowWorkingSet);
        casterRecords_ = context.allocator.createBuffer(
            2u * kWord * CasterCommandCapacity, storage, local, false,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        rasterMap_ = context.allocator.createBuffer(
            static_cast<VkDeviceSize>(MaxClipLevels) * (PagesPerAxis * PagesPerAxis + 256u) * kWord,
            storage, local, false, ProfileMemoryCategory::VirtualShadowWorkingSet);
        const VkExtent2D extent = poolExtent();
        pool_ = context.allocator.createImage2D(extent, VK_FORMAT_D32_SFLOAT,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT, ProfileMemoryCategory::VirtualShadowPhysicalPool);
        // Sampled between frames, as the graph's imported binding says.
        context.uploads.enqueueTransition(pool_, ResourceState::ShaderResource);
        stats_ = context.allocator.createBuffer(sizeof(Statistics),
            storage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, local, false,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        // A buffer the CPU reads back is host-cached (M8b.8c).
        for (VulkanBufferResource& readback : readbacks_)
            readback = context.allocator.createBuffer(sizeof(Statistics),
                VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, true,
                ProfileMemoryCategory::VirtualShadowWorkingSet);

        // The cluster caster stages (mesh) read the state too, when they exist.
        const VkShaderStageFlags stages = kStages |
            (context.vk.hasMeshShader() ? VK_SHADER_STAGE_MESH_BIT_EXT : 0u);
        std::array<VkDescriptorSetLayoutBinding, 13> bindings{};
        for (uint32_t binding = 0; binding < bindings.size(); ++binding) {
            bindings[binding].binding = binding;
            bindings[binding].descriptorCount = 1;
            bindings[binding].stageFlags = stages;
            bindings[binding].descriptorType = binding == 0
                ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                : binding == 7 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        }
        VkDescriptorSetLayoutCreateInfo layoutInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        layoutInfo.pBindings = bindings.data();
        if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout_) != VK_SUCCESS)
            throw std::runtime_error("failed to create the virtual shadow set layout");
        const VkPushConstantRange pushRange{ kStages, 0, kPushBytes };
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        // Set 0 is the virtual shadow state; sets 1 to 3 are the material table,
        // the samplers and the GPU scene, where the conventional caster shaders
        // expect them (the masked fragment stage is shared).
        const std::array<VkDescriptorSetLayout, 4> setLayouts{ setLayout_,
            context.resources.textureTable().materialViewLayout(),
            context.resources.textureTable().samplerLayout(),
            context.meshLayouts.getGpuSceneSetLayout() };
        pipelineLayoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
        pipelineLayoutInfo.pSetLayouts = setLayouts.data();
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &pushRange;
        if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &layoutHandle_) !=
                VK_SUCCESS)
            throw std::runtime_error("failed to create the virtual shadow pipeline layout");
        constexpr std::array<const char*, PipelineCount> shaders{
            "assets/shaders/vsm_mark_comp.spv", "assets/shaders/vsm_age_comp.spv",
            "assets/shaders/vsm_finalize_comp.spv", "assets/shaders/vsm_requests_comp.spv",
            "assets/shaders/vsm_allocate_comp.spv", "assets/shaders/vsm_dirty_comp.spv",
            "assets/shaders/vsm_publish_comp.spv",
            "assets/shaders/vsm_propagate_comp.spv", "assets/shaders/vsm_casters_comp.spv",
            "assets/shaders/vsm_caster_finalize_comp.spv",
            "assets/shaders/vsm_raster_map_comp.spv" };
        for (uint32_t index = 0; index < PipelineCount; ++index)
            pipelines_[index] = createComputePipeline(device, context.pipelineCache,
                layoutHandle_, shaders[index], "virtual shadow");
        createRasterPipelines();

        // Binding 7 is the scene depth (bindDepth).
        const std::array<const VulkanBufferResource*, 13> buffers{ &frameBuffer_, &slots_,
            &table_, &stamps_, &pages_, &work_, &stats_, nullptr, &casterRecords_,
            &candidateBuffer_, &casterCounts_, &casterCommands_, &rasterMap_ };
        for (uint32_t slot = 0; slot < FrameCount; ++slot) {
            sets_[slot] = context.descriptors.allocate(setLayout_);
            std::array<VkDescriptorBufferInfo, 13> infos{};
            std::array<VkWriteDescriptorSet, 13> writes{};
            uint32_t writeCount = 0;
            for (uint32_t binding = 0; binding < buffers.size(); ++binding) {
                if (buffers[binding] == nullptr) continue;
                infos[binding] = { buffers[binding]->buffer, 0, VK_WHOLE_SIZE };
                VkWriteDescriptorSet& write = writes[writeCount++];
                write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                write.dstSet = sets_[slot];
                write.dstBinding = binding;
                write.descriptorCount = 1;
                write.descriptorType = bindings[binding].descriptorType;
                write.pBufferInfo = &infos[binding];
            }
            vkUpdateDescriptorSets(device, writeCount, writes.data(), 0, nullptr);
        }
    }

    void VulkanVirtualShadowFeature::attachClusterGeometry(
        VulkanClusterGeometryFeature& clusters) {
        clusterGeometry_ = &clusters;
        if (enabled_) clusters.createVirtualShadowCasters(setLayout_);
    }

    void VulkanVirtualShadowFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
        residencyPass_ = ids.virtualShadowResidency;
        markLatePass_ = ids.virtualShadowMarkLate;
        rasterPass_ = ids.virtualShadowRaster;
        publishPass_ = ids.virtualShadowPublish;
        poolResource_ = ids.virtualShadowPool;
        // The pool is one persistent image for every frame slot; the executor keeps
        // its layout (sampled between frames, like the conventional maps).
        if (enabled_ && residencyPass_.isValid())
            context_->graph.bindExternalImage(VulkanGlobalBinding, poolResource_, pool_,
                RenderGraph::Access::SampledRead, ExternalSyncPolicy::executorOwned());
        // The graph's depth targets may be new images.
        depthBindings_.fill(VK_NULL_HANDLE);
    }

    void VulkanVirtualShadowFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
        if (!enabled_ || !residencyPass_.isValid()) return;
        graph.registerPass(residencyPass_, { this, &active, &executeResidency,
            "gpu.shadow.virtual.residency", GpuRangePlacement::AfterBarriers });
        graph.registerPass(rasterPass_, { this, &active, &executeRaster,
            "gpu.shadow.virtual.raster", GpuRangePlacement::AfterBarriers, true });
        graph.registerPass(publishPass_, { this, &active, &executePublish,
            "gpu.shadow.virtual.publish", GpuRangePlacement::AfterBarriers });
        graph.registerPass(markLatePass_, { this, &active, &executeMarkLate,
            "gpu.shadow.virtual.mark-late", GpuRangePlacement::AfterBarriers });
    }

    VulkanVirtualShadowDescriptors VulkanVirtualShadowFeature::sampleDescriptors(
        const VkDescriptorImageInfo& fallbackImage) const noexcept {
        if (!enabled_)
            return { fallbackImage, { nullBuffer_.buffer, 0, sizeof(FrameHeader) },
                { nullBuffer_.buffer, 0, VK_WHOLE_SIZE }, { nullBuffer_.buffer, 0, VK_WHOLE_SIZE } };
        return { { fallbackImage.sampler, pool_.view,
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL },
            { frameBuffer_.buffer, 0, sizeof(FrameHeader) },
            { slots_.buffer, 0, VK_WHOLE_SIZE }, { table_.buffer, 0, VK_WHOLE_SIZE } };
    }

    void VulkanVirtualShadowFeature::destroy() noexcept {
        if (context_ == nullptr) return;
        context_->allocator.destroy(nullBuffer_);
        if (enabled_) {
            const VkDevice device = context_->device;
            for (VkPipeline& pipeline : pipelines_) {
                if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
                pipeline = VK_NULL_HANDLE;
            }
            if (clearPipeline_ != VK_NULL_HANDLE)
                vkDestroyPipeline(device, clearPipeline_, nullptr);
            clearPipeline_ = VK_NULL_HANDLE;
            for (VkPipeline& pipeline : casterPipelines_) {
                if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
                pipeline = VK_NULL_HANDLE;
            }
            for (VulkanBufferResource* buffer : { &candidateBuffer_, &casterCounts_,
                    &casterCommands_, &casterRecords_, &rasterMap_ })
                context_->allocator.destroy(*buffer);
            context_->allocator.destroy(pool_);
            if (layoutHandle_ != VK_NULL_HANDLE)
                vkDestroyPipelineLayout(device, layoutHandle_, nullptr);
            if (setLayout_ != VK_NULL_HANDLE)
                vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
            layoutHandle_ = VK_NULL_HANDLE;
            setLayout_ = VK_NULL_HANDLE;
            for (VulkanBufferResource* buffer : { &frameBuffer_, &slots_, &table_, &stamps_,
                    &pages_, &work_, &stats_ })
                context_->allocator.destroy(*buffer);
            for (VulkanBufferResource& readback : readbacks_)
                context_->allocator.destroy(readback);
        }
        context_ = nullptr;
    }

    void VulkanVirtualShadowFeature::stageCasters(std::span<const uint32_t> indexedPrimitives,
        const ShadowCasterSubmission& casters, uint32_t frameIndex) {
        const VulkanIndirectScene scene = context_->gpuScene.indirectScene(frameIndex);
        // The caster set changes with the submission's membership revision (zero:
        // unknown, rebuilt every frame), as for the conventional view cullers, and
        // when the cluster split takes a different number of primitives.
        if (!membershipKnown_ || casters.membershipRevision == 0u ||
            casters.membershipRevision != membershipRevision_ ||
            indexedPrimitives.size() != membershipPrimitives_) {
            bins_.clear();
            candidates_.clear();
            unsortedCandidates_.clear();
            // ADR-0022 section 5: on pages the level of detail follows the page's
            // texel size, within one texel of error.
            const GpuSceneIndirectFallbackReason reason = buildIndirectMembership(scene,
                vulkanIndirectAssets(*context_), indexedPrimitives,
                GpuSceneConsumerShadow, 1.0f, 15u,
                { .bins = bins_, .candidates = candidates_,
                  .unsortedCandidates = unsortedCandidates_, .binCursor = binCursorScratch_,
                  .primitiveBin = primitiveBinScratch_ });
            castersValid_ = reason == GpuSceneIndirectFallbackReason::None &&
                bins_.size() <= CasterBinLimit && candidates_.size() <= CasterCandidateCapacity;
            if (!castersValid_) {
                bins_.clear();
                candidates_.clear();
            }
            membershipRevision_ = casters.membershipRevision;
            membershipPrimitives_ = indexedPrimitives.size();
            membershipKnown_ = true;
            candidatesDirty_ = true;
        }
        stagedDirectCasters_ = static_cast<uint32_t>(casters.directPackets.size());
        stagedCasters_ = {};
        stagedCasters_.candidateCount = static_cast<uint32_t>(candidates_.size());
        stagedCasters_.binCount = static_cast<uint32_t>(bins_.size());
        stagedCasters_.binCapacity = CasterCommandCapacity /
            (std::max)(stagedCasters_.binCount, 1u);
        stagedCasters_.dirtyCapacity = CasterDirtyCapacity;
        stagedCasters_.dirty = layout_.dirty;
        stagedCasters_.lodErrorTexels = 1.0f;
        stagedCasters_.triangleBudget = settings_.casterTrianglesPerFrame;
        stagedCasters_.transformCount = scene.published.transforms;
        stagedCasters_.instanceCount = scene.published.instances;
        stagedCasters_.primitiveCount = scene.published.primitives;
        stagedCasters_.geometryCount = scene.published.geometries;
    }

    void VulkanVirtualShadowFeature::stage(
        std::span<const DirectionalShadowFramePacket> shadows,
        const ShadowCasterSubmission& casters, uint64_t casterRevision) {
        if (!enabled_) return;
        const uint32_t slot = context_->scheduler.currentFrameIndex();
        const ViewTransportRecord& view = context_->gpuScene.views()[slot];
        const VirtualShadowSettings& live = settings_;

        ++frameCounter_;
        stagedFrame_ = {};
        stagedFrame_.frame = frameCounter_;
        stagedFrame_.slotCount = settings_.mapSlots;
        stagedFrame_.poolPages = settings_.poolPages;
        stagedFrame_.rasterBudgetPages = live.rasterPagesPerFrame;
        stagedFrame_.directionalFirstSlot = DirectionalFirstSlot;
        stagedFrame_.resolutionBias = live.resolutionBias;
        stagedFrame_.cameraPosition[0] = view.cameraPosition.x;
        stagedFrame_.cameraPosition[1] = view.cameraPosition.y;
        stagedFrame_.cameraPosition[2] = view.cameraPosition.z;
        stagedFrame_.cameraPosition[3] = 1.0f;
        stagedSlots_ = {};

        if (!shadows.empty()) {
            const DirectionalShadowSelection& light = shadows.front().selection;
            const uint32_t firstLevel = live.firstClipLevel;
            const uint32_t lastLevel = (std::max)(firstLevel, clipLevelForDistance(
                static_cast<double>(coverageMeters_)));
            // A new light, direction or level mapping is a new projection: every
            // page the directional slots hold is released this frame.
            // M7.8.3 stopgap: so is a changed caster set (one moving object redraws
            // every page of the light until M7.8.4 invalidates per page).
            const bool reset = !hadLight_ || !(light.owner == lightOwner_) ||
                light.lightForward != lightForward_ || firstLevel != firstLevel_ ||
                casterRevision != casterRevision_;
            casterRevision_ = casterRevision;
            DirectionalVirtualShadowClipConfig config{};
            config.lightOwner = light.owner;
            config.projectionRevision = 1;
            config.staticCasterRevision = 1;
            config.dynamicCasterRevision = 1;
            config.focusWorld = glm::vec3(view.cameraPosition);
            config.lightForward = light.lightForward;
            config.finestWorldSpan = clipLevelSpanMeters(firstLevel);
            config.levelCount = lastLevel - firstLevel + 1u;
            config.virtualResolutionTexels = VirtualTexels;
            config.pageSizeTexels = PageTexels;
            try {
                const DirectionalVirtualShadowClipPlan plan =
                    buildDirectionalVirtualShadowClips(config);
                for (uint32_t index = 0; index < plan.levelCount; ++index) {
                    SlotRecord& record = stagedSlots_[index];
                    record.worldToClip = plan.clips[index].worldToShadowClip;
                    record.originPageX = static_cast<int32_t>(plan.clips[index].worldPageOriginX);
                    record.originPageY = static_cast<int32_t>(plan.clips[index].worldPageOriginY);
                    record.flags = SlotActive | SlotDirectional | (reset ? SlotReset : 0u);
                    record.worldUnitsPerTexel = static_cast<float>(plan.worldUnitsPerTexel[index]);
                    record.level = firstLevel + index;
                }
                stagedFrame_.directionalLevelCount = plan.levelCount;
                stagedFrame_.directionalFirstLevel = firstLevel;
                stagedFrame_.directionalLightSlot = light.lightSlot + 1u;
                const DirectionalShadowFramePacket& packet = shadows.front();
                stagedFrame_.directionalFilter[0] = std::tan(glm::radians(
                    0.5f * packet.sourceAngularDiameterDegrees));
                stagedFrame_.directionalFilter[1] =
                    static_cast<float>(packet.filterProfile.filterSamples);
                stagedFrame_.directionalFilter[2] = packet.filterProfile.contactHardening
                    ? static_cast<float>(packet.filterProfile.blockerSearchSamples) : 0.0f;
                stagedFrame_.directionalFilter[3] = packet.filterProfile.maximumPenumbraTexels;
                lightOwner_ = light.owner;
                lightForward_ = light.lightForward;
                firstLevel_ = firstLevel;
                hadLight_ = true;
            } catch (const std::exception&) {
                // An unrepresentable clip stack publishes no levels: its pages are
                // released and the light takes its fallback.
                stagedSlots_ = {};
                stagedFrame_.directionalLevelCount = 0;
                stagedFrame_.directionalLightSlot = 0;
                hadLight_ = false;
                if (CpuProfiler* profiler = context_->profiler)
                    profiler->recordCounter("shadow.virtual.clip.rejected", 1);
            }
        } else {
            hadLight_ = false;
        }
        // M7.8.2d: clustered primitives leave the indexed caster list and are
        // selected per clip level against the pages drawn this frame.
        std::span<const uint32_t> indexedPrimitives = casters.gpuScenePrimitiveIndices;
        stagedClusters_ = false;
        if (clusterGeometry_ != nullptr && clusterGeometry_->virtualShadowCastersEnabled() &&
            stagedFrame_.directionalLevelCount != 0u) {
            std::array<VulkanClusterGeometryFeature::ShadowView, MaxClipLevels> views{};
            for (uint32_t index = 0; index < stagedFrame_.directionalLevelCount; ++index) {
                auto& levelView = views[index];
                std::memcpy(levelView.worldToClip, &stagedSlots_[index].worldToClip,
                    sizeof(levelView.worldToClip));
                levelView.worldUnitsPerTexel = stagedSlots_[index].worldUnitsPerTexel;
                levelView.key = index;
                levelView.pageSlot = DirectionalFirstSlot + index;
            }
            indexedPrimitives = clusterGeometry_->planShadowCasters(
                VulkanClusterGeometryFeature::ShadowSetKind::Virtual, slot,
                casters.gpuScenePrimitiveIndices, context_->gpuScene.indirectScene(slot),
                std::span(views.data(), stagedFrame_.directionalLevelCount));
            stagedClusters_ = clusterGeometry_->shadowWork(
                VulkanClusterGeometryFeature::ShadowSetKind::Virtual, slot);
        }
        stageCasters(indexedPrimitives, casters, slot);

        // The vertical focal scale; the residency pass turns it into radians per
        // output pixel with the scene extent.
        stagedFocal_ = std::abs(view.projection[1][1]);
        staged_ = true;
    }

    bool VulkanVirtualShadowFeature::active(void* owner, const VulkanFrameRecordContext&) {
        return static_cast<const VulkanVirtualShadowFeature*>(owner)->staged_;
    }

    void VulkanVirtualShadowFeature::barrier(VkCommandBuffer cmd, VkPipelineStageFlags source,
        VkAccessFlags sourceAccess, VkPipelineStageFlags destination,
        VkAccessFlags destinationAccess) const {
        VkMemoryBarrier memory{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        memory.srcAccessMask = sourceAccess;
        memory.dstAccessMask = destinationAccess;
        vkCmdPipelineBarrier(cmd, source, destination, 0, 1, &memory, 0, nullptr, 0, nullptr);
    }

    void VulkanVirtualShadowFeature::bindDepth(uint32_t slot) {
        const VulkanFrameContextTargets& targets = context_->frameTargets.get(slot);
        if (depthBindings_[slot] == targets.depth.view) return;
        const VkDescriptorImageInfo info{ context_->frameTargets.integerSampler(),
            targets.depth.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        write.dstSet = sets_[slot];
        write.dstBinding = 7;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(context_->device, 1, &write, 0, nullptr);
        depthBindings_[slot] = targets.depth.view;
    }

    void VulkanVirtualShadowFeature::recordMark(VkCommandBuffer cmd, uint32_t slot,
        VkExtent2D extent, uint32_t stampFrame) {
        const ViewTransportRecord& view = context_->gpuScene.views()[slot];
        MarkPush push{};
        push.inverseViewProjection = view.inverseView * view.jitteredInverseProjection;
        push.cameraPosition = glm::vec4(glm::vec3(view.cameraPosition), 1.0f);
        push.extent[0] = extent.width;
        push.extent[1] = extent.height;
        push.stampFrame = stampFrame;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[Mark]);
        vkCmdPushConstants(cmd, layoutHandle_, kStages, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (extent.width + 7u) / 8u, (extent.height + 7u) / 8u, 1);
    }

    void VulkanVirtualShadowFeature::executeResidency(void* owner, VulkanPassContext& context) {
        auto& self = *static_cast<VulkanVirtualShadowFeature*>(owner);
        const VkCommandBuffer cmd = context.commandBuffer;
        const uint32_t slot = context.frame.frameIndex;
        const WorkLayout& layout = self.layout_;
        const uint32_t levels = self.stagedFrame_.directionalLevelCount;
        constexpr VkPipelineStageFlags compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;

        // The last frame's shader writes and statistics copy, before this frame's
        // uploads and clears.
        self.barrier(cmd, compute | transfer, kShaderReadWrite | VK_ACCESS_TRANSFER_READ_BIT,
            transfer, VK_ACCESS_TRANSFER_WRITE_BIT);
        if (!self.initialised_) {
            vkCmdFillBuffer(cmd, self.table_.buffer, 0, VK_WHOLE_SIZE, 0u);
            vkCmdFillBuffer(cmd, self.stamps_.buffer, 0, VK_WHOLE_SIZE, 0u);
            vkCmdFillBuffer(cmd, self.slots_.buffer, 0, VK_WHOLE_SIZE, 0u);
            vkCmdFillBuffer(cmd, self.work_.buffer, 0, VK_WHOLE_SIZE, 0u);
            // Every page free: PageRecord::entry is FreePageEntry (all ones).
            vkCmdFillBuffer(cmd, self.pages_.buffer, 0, VK_WHOLE_SIZE, FreePageEntry);
            self.initialised_ = true;
            // The per-frame uploads and clears below write the same buffers.
            self.barrier(cmd, transfer, VK_ACCESS_TRANSFER_WRITE_BIT, transfer,
                VK_ACCESS_TRANSFER_WRITE_BIT);
        }
        FrameHeader header = self.stagedFrame_;
        const float height = static_cast<float>((std::max)(context.frame.sceneExtent.height, 1u));
        header.pixelAngle = self.stagedFocal_ > 0.0f ? 2.0f / (self.stagedFocal_ * height) : 0.0f;
        const PoolGrid grid = poolGrid(self.settings_.poolPages);
        header.poolTilesPerRow = grid.tilesPerRow;
        header.poolTileRows = grid.tileRows;
        vkCmdUpdateBuffer(cmd, self.frameBuffer_.buffer, 0, sizeof(header), &header);
        vkCmdUpdateBuffer(cmd, self.slots_.buffer,
            static_cast<VkDeviceSize>(DirectionalFirstSlot) * sizeof(SlotRecord),
            sizeof(self.stagedSlots_), self.stagedSlots_.data());
        vkCmdFillBuffer(cmd, self.work_.buffer, 0, HeaderWords * kWord, 0u);
        vkCmdFillBuffer(cmd, self.work_.buffer, layout.pageCounts * kWord,
            static_cast<VkDeviceSize>(layout.pageBlocks) * PageClasses * kWord, 0u);
        vkCmdFillBuffer(cmd, self.work_.buffer, layout.requestCounts * kWord,
            static_cast<VkDeviceSize>(layout.requestBlocks) * RequestClasses * kWord, 0u);
        vkCmdFillBuffer(cmd, self.work_.buffer, layout.dirtyCounts * kWord,
            static_cast<VkDeviceSize>(layout.pageBlocks) * RequestClasses * kWord, 0u);
        vkCmdFillBuffer(cmd, self.stats_.buffer, 0, VK_WHOLE_SIZE, 0u);
        vkCmdFillBuffer(cmd, self.casterCounts_.buffer, 0, VK_WHOLE_SIZE, 0u);
        vkCmdFillBuffer(cmd, self.rasterMap_.buffer, 0, VK_WHOLE_SIZE, 0u);
        if (self.candidatesDirty_) {
            // The caster table changes with membership only; vkCmdUpdateBuffer
            // takes at most 65,536 bytes a call.
            const auto* bytes = reinterpret_cast<const std::byte*>(self.candidates_.data());
            const VkDeviceSize total = self.candidates_.size() *
                sizeof(GpuSceneIndirectCandidate);
            for (VkDeviceSize offset = 0; offset < total; offset += 65'536u)
                vkCmdUpdateBuffer(cmd, self.candidateBuffer_.buffer, offset,
                    (std::min)(VkDeviceSize{ 65'536u }, total - offset), bytes + offset);
            self.candidatesDirty_ = false;
        }
        self.barrier(cmd, transfer, VK_ACCESS_TRANSFER_WRITE_BIT, compute,
            kShaderReadWrite | VK_ACCESS_UNIFORM_READ_BIT);

        self.bindDepth(slot);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.layoutHandle_, 0, 1,
            &self.sets_[slot], 0, nullptr);
        const auto between = [&] {
            self.barrier(cmd, compute, kShaderReadWrite, compute, kShaderReadWrite);
        };
        if (levels != 0u) {
            self.recordMark(cmd, slot, context.frame.sceneExtent, self.stagedFrame_.frame);
            between();
        }
        WorkPush work{};
        std::memcpy(work.layout, &layout, sizeof(work.layout));
        const auto dispatch = [&](Pipeline pipeline, uint32_t mode, uint32_t groups) {
            if (groups == 0u) return;
            work.mode = mode;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelines_[pipeline]);
            vkCmdPushConstants(cmd, self.layoutHandle_, kStages, 0,
                sizeof(work), &work);
            vkCmdDispatch(cmd, groups, 1, 1);
            between();
        };
        const auto finalize = [&](uint32_t counts, uint32_t blocks, uint32_t classes,
            uint32_t headerWord) {
            const FinalizePush push{ counts, blocks, classes, headerWord };
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelines_[Finalize]);
            vkCmdPushConstants(cmd, self.layoutHandle_, kStages, 0,
                sizeof(push), &push);
            vkCmdDispatch(cmd, 1, 1, 1);
            between();
        };
        // Ageing runs every frame, so pages of a light that went away are released.
        dispatch(Age, 0, layout.pageBlocks);
        finalize(layout.pageCounts, layout.pageBlocks, PageClasses, HeaderAvailable);
        dispatch(Age, 1, layout.pageBlocks);
        if (levels != 0u) {
            const uint32_t scanBlocks = levels * layout.scanBlocksPerSlot;
            dispatch(Requests, 0, scanBlocks);
            finalize(layout.requestCounts, scanBlocks, RequestClasses, HeaderRequests);
            dispatch(Requests, 1, scanBlocks);
            const uint32_t requestGroups = (layout.requestCapacity + 63u) / 64u;
            dispatch(Allocate, 0, requestGroups);
            // The dirty list: pending pages requested this frame. Without a caster
            // set that can be drawn, nothing is drawn or published (pages stay
            // pending and the light takes its fallback).
            if (self.castersValid_) {
                dispatch(Dirty, 0, layout.pageBlocks);
                finalize(layout.dirtyCounts, layout.pageBlocks, RequestClasses, HeaderDirty);
                dispatch(Dirty, 1, layout.pageBlocks);
                dispatch(Dirty, 2, 1);
                self.recordCasterCompaction(cmd, slot);
                if (self.stagedClusters_) {
                    // The pages drawn this frame are final now: map them and
                    // select the cluster casters against the map.
                    dispatch(RasterMap, 0, (self.settings_.poolPages + 63u) / 64u);
                    self.clusterGeometry_->recordVirtualShadowSelect(cmd, slot,
                        self.sets_[slot]);
                    // The cluster selection bound its own layout.
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                        self.layoutHandle_, 0, 1, &self.sets_[slot], 0, nullptr);
                }
            }
        }
        // The raster reads the dirty list and its draw arguments (the cluster
        // casters' mesh stage reads the page records and slots).
        self.barrier(cmd, compute, kShaderReadWrite,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                (self.stagedClusters_ ? VK_PIPELINE_STAGE_MESH_SHADER_BIT_EXT : 0u),
            VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    }

    void VulkanVirtualShadowFeature::executeRaster(void* owner, VulkanPassContext& context) {
        auto& self = *static_cast<VulkanVirtualShadowFeature*>(owner);
        if (self.stagedFrame_.directionalLevelCount == 0u) return;
        const VkCommandBuffer cmd = context.commandBuffer;
        const VkExtent2D extent = self.poolExtent();
        context.beginRendering();
        const VkViewport viewport{ 0.0f, 0.0f, static_cast<float>(extent.width),
            static_cast<float>(extent.height), 0.0f, 1.0f };
        const VkRect2D scissor{ { 0, 0 }, extent };
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, self.layoutHandle_, 0, 1,
            &self.sets_[context.frame.frameIndex], 0, nullptr);
        // Every page drawn this frame starts from the far depth.
        const uint32_t dirty = self.layout_.dirty;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, self.clearPipeline_);
        vkCmdPushConstants(cmd, self.layoutHandle_, kStages, 0, sizeof(dirty), &dirty);
        vkCmdDrawIndirect(cmd, self.work_.buffer, HeaderClearDraw * kWord, 1, 0);
        vkCmdSetDepthBias(cmd, VulkanDirectionalShadowMap::DepthBiasConstant, 0.0f,
            VulkanDirectionalShadowMap::DepthBiasSlope);
        self.recordCasterDraws(cmd, context.frame.frameIndex);
        // M7.8.2d: the cluster casters of the pages drawn this frame.
        if (self.stagedClusters_)
            self.clusterGeometry_->recordVirtualShadowDraw(cmd, context.frame.frameIndex,
                self.sets_[context.frame.frameIndex]);
        context.endRendering();
        // The scene passes after this one keep the viewport the opaque pass set.
        const VkExtent2D scene = self.context_->frameTargets.extent();
        const VkViewport sceneViewport{ 0.0f, 0.0f, static_cast<float>(scene.width),
            static_cast<float>(scene.height), 0.0f, 1.0f };
        const VkRect2D sceneScissor{ { 0, 0 }, scene };
        vkCmdSetViewport(cmd, 0, 1, &sceneViewport);
        vkCmdSetScissor(cmd, 0, 1, &sceneScissor);
    }

    void VulkanVirtualShadowFeature::executePublish(void* owner, VulkanPassContext& context) {
        auto& self = *static_cast<VulkanVirtualShadowFeature*>(owner);
        const uint32_t levels = self.stagedFrame_.directionalLevelCount;
        if (levels == 0u) return;
        const VkCommandBuffer cmd = context.commandBuffer;
        constexpr VkPipelineStageFlags compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        const auto between = [&] {
            self.barrier(cmd, compute, kShaderReadWrite, compute, kShaderReadWrite);
        };
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.layoutHandle_, 0, 1,
            &self.sets_[context.frame.frameIndex], 0, nullptr);
        WorkPush work{};
        std::memcpy(work.layout, &self.layout_, sizeof(work.layout));
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelines_[Publish]);
        vkCmdPushConstants(cmd, self.layoutHandle_, kStages, 0, sizeof(work), &work);
        vkCmdDispatch(cmd, (self.settings_.poolPages + 63u) / 64u, 1, 1);
        between();
        for (uint32_t level = levels; level-- > 0u;) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelines_[Propagate]);
            vkCmdPushConstants(cmd, self.layoutHandle_, kStages, 0, sizeof(level), &level);
            vkCmdDispatch(cmd, PagesPerAxis * PagesPerAxis / 64u, 1, 1);
            between();
        }
        // The lighting passes read the header, slots and page table.
        self.barrier(cmd, compute, kShaderReadWrite, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT);
    }

    void VulkanVirtualShadowFeature::recordCasterCompaction(VkCommandBuffer cmd,
        uint32_t frameIndex) {
        if (stagedCasters_.candidateCount == 0u) return;
        constexpr VkPipelineStageFlags compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layoutHandle_, 3, 1,
            &context_->gpuScene.descriptorSets()[frameIndex], 0, nullptr);
        CasterParameters parameters = stagedCasters_;
        const uint32_t groupsX = (parameters.candidateCount + 63u) / 64u;
        const uint32_t groupsY = (CasterDirtyCapacity + 63u) / 64u;
        const auto pass = [&](Pipeline pipeline, uint32_t mode, uint32_t x, uint32_t y) {
            parameters.mode = mode;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[pipeline]);
            vkCmdPushConstants(cmd, layoutHandle_, kStages, 0, sizeof(parameters), &parameters);
            vkCmdDispatch(cmd, x, y, 1);
            barrier(cmd, compute, kShaderReadWrite, compute, kShaderReadWrite);
        };
        // Count per (page, bin); accept the pages whose commands fit; write.
        pass(Casters, 0, groupsX, groupsY);
        pass(CasterFinalize, 0, 1, 1);
        pass(Casters, 1, groupsX, groupsY);
    }

    void VulkanVirtualShadowFeature::recordCasterDraws(VkCommandBuffer cmd,
        uint32_t frameIndex) {
        if (!castersValid_ || stagedCasters_.candidateCount == 0u) return;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layoutHandle_, 3, 1,
            &context_->gpuScene.descriptorSets()[frameIndex], 0, nullptr);
        bool materialsBound = false;
        VkPipeline bound = VK_NULL_HANDLE;
        for (uint32_t binIndex = 0; binIndex < bins_.size(); ++binIndex) {
            const VulkanIndirectBin& bin = bins_[binIndex];
            const VkPipeline pipeline = casterPipelines_[(bin.alphaMasked ? 1u : 0u) |
                (bin.doubleSided ? 2u : 0u)];
            if (pipeline != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = pipeline;
            }
            if (bin.alphaMasked && !materialsBound) {
                context_->resources.bindMaterialDescriptors(cmd, frameIndex, layoutHandle_);
                materialsBound = true;
            }
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &bin.vertexBuffer, &zero);
            vkCmdBindIndexBuffer(cmd, bin.indexBuffer, 0, bin.indexType);
            // Each bin owns binCapacity commands; its count is the finalize pass's.
            vkCmdDrawIndexedIndirectCount(cmd, casterCommands_.buffer,
                static_cast<VkDeviceSize>(binIndex) * stagedCasters_.binCapacity *
                    sizeof(GpuSceneIndexedIndirectCommand),
                casterCounts_.buffer,
                (static_cast<VkDeviceSize>(CasterDirtyCapacity) * CasterBinLimit +
                    CasterBinLimit + binIndex) * kWord,
                stagedCasters_.binCapacity, sizeof(GpuSceneIndexedIndirectCommand));
        }
    }

    void VulkanVirtualShadowFeature::createRasterPipelines() {
        const VkDevice device = context_->device;
        const auto loadModule = [&](const char* path) {
            const std::vector<char> code = readFile(std::string(PROJECT_ROOT_DIR) + path);
            VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
            moduleInfo.codeSize = code.size();
            moduleInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
            VkShaderModule module = VK_NULL_HANDLE;
            if (vkCreateShaderModule(device, &moduleInfo, nullptr, &module) != VK_SUCCESS)
                throw std::runtime_error(std::string("failed to create shader module ") + path);
            return module;
        };
        // Depth-only pipelines over the pool (dynamic rendering, D32).
        //   attributes 0: no vertex input (the tile clear); 1: position; 4: the
        //   masked caster's position, colour and both texture coordinates.
        const auto create = [&](const char* vertexPath, const char* fragmentPath,
            uint32_t attributeCount, VkCullModeFlags cull, VkCompareOp compare,
            bool depthBias) {
            const VkShaderModule vertex = loadModule(vertexPath);
            const VkShaderModule fragment = fragmentPath != nullptr
                ? loadModule(fragmentPath) : VK_NULL_HANDLE;
            std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
            stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr };
            stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr };
            const auto binding = VulkanVertexUtils::getBindingDescription();
            const std::array<VkVertexInputAttributeDescription, 4> attributes{{
                { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos) },
                { 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, color) },
                { 3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv0) },
                { 5, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv1) },
            }};
            VkPipelineVertexInputStateCreateInfo vertexInput{
                VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
            if (attributeCount != 0u) {
                vertexInput.vertexBindingDescriptionCount = 1;
                vertexInput.pVertexBindingDescriptions = &binding;
                vertexInput.vertexAttributeDescriptionCount = attributeCount;
                vertexInput.pVertexAttributeDescriptions = attributes.data();
            }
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
            raster.cullMode = cull;
            // The canonical raster convention (imported front faces are clockwise).
            raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
            raster.depthBiasEnable = depthBias ? VK_TRUE : VK_FALSE;
            raster.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo multisample{
                VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo depth{
                VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
            depth.depthTestEnable = VK_TRUE;
            depth.depthWriteEnable = VK_TRUE;
            depth.depthCompareOp = compare;
            VkPipelineColorBlendStateCreateInfo blend{
                VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            const std::array<VkDynamicState, 3> dynamicValues{ VK_DYNAMIC_STATE_VIEWPORT,
                VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS };
            VkPipelineDynamicStateCreateInfo dynamic{
                VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            dynamic.dynamicStateCount = depthBias ? 3u : 2u;
            dynamic.pDynamicStates = dynamicValues.data();
            VkPipelineRenderingCreateInfo rendering{
                VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
            rendering.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
            VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
            info.pNext = &rendering;
            info.stageCount = fragment != VK_NULL_HANDLE ? 2u : 1u;
            info.pStages = stages.data();
            info.pVertexInputState = &vertexInput;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &multisample;
            info.pDepthStencilState = &depth;
            info.pColorBlendState = &blend;
            info.pDynamicState = &dynamic;
            info.layout = layoutHandle_;
            VkPipeline pipeline = VK_NULL_HANDLE;
            const VkResult result = vkCreateGraphicsPipelines(device, context_->pipelineCache,
                1, &info, nullptr, &pipeline);
            vkDestroyShaderModule(device, vertex, nullptr);
            if (fragment != VK_NULL_HANDLE) vkDestroyShaderModule(device, fragment, nullptr);
            if (result != VK_SUCCESS)
                throw std::runtime_error(std::string("failed to create pipeline ") + vertexPath);
            return pipeline;
        };
        clearPipeline_ = create("assets/shaders/vsm_clear_vert.spv", nullptr, 0,
            VK_CULL_MODE_NONE, VK_COMPARE_OP_ALWAYS, false);
        // One-sided materials cast one-sided; double-sided materials and mirrored
        // instances cast from both faces (the bin's flag carries both).
        for (uint32_t variant = 0; variant < casterPipelines_.size(); ++variant) {
            const bool masked = (variant & 1u) != 0u;
            const bool doubleSided = (variant & 2u) != 0u;
            casterPipelines_[variant] = create(
                masked ? "assets/shaders/vsm_caster_masked_vert.spv"
                    : "assets/shaders/vsm_caster_opaque_vert.spv",
                masked ? "assets/shaders/directional_shadow_gpu_scene_mask_frag.spv" : nullptr,
                masked ? 4u : 1u,
                doubleSided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT,
                VK_COMPARE_OP_LESS_OR_EQUAL, true);
        }
    }

    void VulkanVirtualShadowFeature::executeMarkLate(void* owner, VulkanPassContext& context) {
        auto& self = *static_cast<VulkanVirtualShadowFeature*>(owner);
        const VkCommandBuffer cmd = context.commandBuffer;
        const uint32_t slot = context.frame.frameIndex;
        constexpr VkPipelineStageFlags compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
        if (self.stagedFrame_.directionalLevelCount != 0u) {
            // Receivers the opaque forward pass added to the depth buffer ask for
            // their pages for the next frame; a coarser level covers them until then.
            self.bindDepth(slot);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.layoutHandle_, 0,
                1, &self.sets_[slot], 0, nullptr);
            self.recordMark(cmd, slot, context.frame.sceneExtent, self.stagedFrame_.frame + 1u);
        }
        self.barrier(cmd, compute, kShaderReadWrite, transfer, VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy copy{ 0, 0, sizeof(Statistics) };
        vkCmdCopyBuffer(cmd, self.stats_.buffer, self.readbacks_[slot].buffer, 1, &copy);
        self.barrier(cmd, transfer, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_HOST_READ_BIT);
        self.readbackPending_[slot] = true;
        self.staged_ = false;
    }

    void VulkanVirtualShadowFeature::onFrameSlotRetired(uint32_t frameIndex) {
        if (!enabled_ || !readbackPending_[frameIndex]) return;
        readbackPending_[frameIndex] = false;
        std::memcpy(&statistics_, readbacks_[frameIndex].mapped, sizeof(statistics_));
        statistics_.frame = frameCounter_;
        if (CpuProfiler* profiler = context_->profiler) {
            profiler->recordCounter("shadow.virtual.pages.requested", statistics_.requested);
            profiler->recordCounter("shadow.virtual.pages.fallback_requested",
                statistics_.fallbackRequested);
            profiler->recordCounter("shadow.virtual.pages.resident", statistics_.resident);
            profiler->recordCounter("shadow.virtual.pages.allocated", statistics_.allocated);
            profiler->recordCounter("shadow.virtual.pages.evicted", statistics_.evicted);
            profiler->recordCounter("shadow.virtual.pages.released", statistics_.released);
            profiler->recordCounter("shadow.virtual.pages.published", statistics_.published);
            profiler->recordCounter("shadow.virtual.pages.over_budget", statistics_.overBudget);
            profiler->recordCounter("shadow.virtual.pages.failed", statistics_.failed);
            profiler->recordCounter("shadow.virtual.casters.commands",
                statistics_.casterCommands);
            profiler->recordCounter("shadow.virtual.casters.deferred_pages",
                statistics_.casterDeferred);
            profiler->recordCounter("shadow.virtual.casters.truncated",
                statistics_.casterTruncated);
            profiler->recordCounter("shadow.virtual.casters.triangles",
                static_cast<uint64_t>(statistics_.casterTriangles) * 64u);
            profiler->recordCounter("shadow.virtual.casters.candidates",
                stagedCasters_.candidateCount);
            profiler->recordCounter("shadow.virtual.casters.unplanned", castersValid_ ? 0 : 1);
            // Casters with no GPU-scene index are not drawn into pages yet.
            profiler->recordCounter("shadow.virtual.casters.direct_skipped",
                stagedDirectCasters_);
            if (clusterGeometry_ != nullptr) {
                const auto& clusters = clusterGeometry_->shadowStatistics(
                    VulkanClusterGeometryFeature::ShadowSetKind::Virtual);
                profiler->recordCounter("shadow.virtual.clusters.items", clusters.items);
                profiler->recordCounter("shadow.virtual.clusters.tested",
                    clusters.testedClusters);
                profiler->recordCounter("shadow.virtual.clusters.selected",
                    clusters.selectedClusters);
                profiler->recordCounter("shadow.virtual.clusters.overflow",
                    clusters.overflowClusters);
                profiler->recordCounter("shadow.virtual.clusters.visited_nodes",
                    clusters.visitedNodes);
            }
            profiler->recordCounter("shadow.virtual.pool_pages", settings_.poolPages);
            profiler->recordCounter("shadow.virtual.clip.levels",
                stagedFrame_.directionalLevelCount);
        }
    }

} // namespace Iridium
