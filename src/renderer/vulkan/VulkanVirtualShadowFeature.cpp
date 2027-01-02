#include "VulkanVirtualShadowFeature.h"

#include "DescriptorAllocator.h"
#include "VulkanFrameTargets.h"
#include "VulkanGpuSceneState.h"
#include "VulkanIndirectCullerShared.h"
#include "profiling/CpuProfiler.h"
#include "renderer/rhi/VirtualShadowMap.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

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

        constexpr uint32_t kPushWords = sizeof(MarkPush) / sizeof(uint32_t);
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
        if (!enabled_) return;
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
        work_ = context.allocator.createBuffer(layout_.totalWords * kWord, storage, local,
            false, ProfileMemoryCategory::VirtualShadowWorkingSet);
        stats_ = context.allocator.createBuffer(sizeof(Statistics),
            storage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, local, false,
            ProfileMemoryCategory::VirtualShadowWorkingSet);
        // A buffer the CPU reads back is host-cached (M8b.8c).
        for (VulkanBufferResource& readback : readbacks_)
            readback = context.allocator.createBuffer(sizeof(Statistics),
                VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, true,
                ProfileMemoryCategory::VirtualShadowWorkingSet);

        std::array<VkDescriptorSetLayoutBinding, 8> bindings{};
        for (uint32_t binding = 0; binding < bindings.size(); ++binding) {
            bindings[binding].binding = binding;
            bindings[binding].descriptorCount = 1;
            bindings[binding].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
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
        layoutHandle_ = createComputePipelineLayout(device, std::span(&setLayout_, 1),
            kPushWords, "virtual shadow");
        constexpr std::array<const char*, PipelineCount> shaders{
            "assets/shaders/vsm_mark_comp.spv", "assets/shaders/vsm_age_comp.spv",
            "assets/shaders/vsm_finalize_comp.spv", "assets/shaders/vsm_requests_comp.spv",
            "assets/shaders/vsm_allocate_comp.spv", "assets/shaders/vsm_dirty_comp.spv",
            "assets/shaders/vsm_publish_comp.spv",
            "assets/shaders/vsm_propagate_comp.spv" };
        for (uint32_t index = 0; index < PipelineCount; ++index)
            pipelines_[index] = createComputePipeline(device, context.pipelineCache,
                layoutHandle_, shaders[index], "virtual shadow");

        const std::array<const VulkanBufferResource*, 7> buffers{ &frameBuffer_, &slots_,
            &table_, &stamps_, &pages_, &work_, &stats_ };
        for (uint32_t slot = 0; slot < FrameCount; ++slot) {
            sets_[slot] = context.descriptors.allocate(setLayout_);
            std::array<VkDescriptorBufferInfo, 7> infos{};
            std::array<VkWriteDescriptorSet, 7> writes{};
            for (uint32_t binding = 0; binding < 7; ++binding) {
                infos[binding] = { buffers[binding]->buffer, 0, VK_WHOLE_SIZE };
                writes[binding] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                writes[binding].dstSet = sets_[slot];
                writes[binding].dstBinding = binding;
                writes[binding].descriptorCount = 1;
                writes[binding].descriptorType = bindings[binding].descriptorType;
                writes[binding].pBufferInfo = &infos[binding];
            }
            vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()), writes.data(),
                0, nullptr);
        }
    }

    void VulkanVirtualShadowFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
        residencyPass_ = ids.virtualShadowResidency;
        markLatePass_ = ids.virtualShadowMarkLate;
        // The graph's depth targets may be new images.
        depthBindings_.fill(VK_NULL_HANDLE);
    }

    void VulkanVirtualShadowFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
        if (!enabled_ || !residencyPass_.isValid()) return;
        graph.registerPass(residencyPass_, { this, &active, &executeResidency,
            "gpu.shadow.virtual.residency", GpuRangePlacement::AfterBarriers });
        graph.registerPass(markLatePass_, { this, &active, &executeMarkLate,
            "gpu.shadow.virtual.mark-late", GpuRangePlacement::AfterBarriers });
    }

    void VulkanVirtualShadowFeature::destroy() noexcept {
        if (context_ == nullptr) return;
        if (enabled_) {
            const VkDevice device = context_->device;
            for (VkPipeline& pipeline : pipelines_) {
                if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
                pipeline = VK_NULL_HANDLE;
            }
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

    void VulkanVirtualShadowFeature::stage(
        std::span<const DirectionalShadowFramePacket> shadows) {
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
        stagedSlots_ = {};

        if (!shadows.empty()) {
            const DirectionalShadowSelection& light = shadows.front().selection;
            const uint32_t firstLevel = live.firstClipLevel;
            const uint32_t lastLevel = (std::max)(firstLevel, clipLevelForDistance(
                static_cast<double>(coverageMeters_)));
            // A new light, direction or level mapping is a new projection: every
            // page the directional slots hold is released this frame.
            const bool reset = !hadLight_ || !(light.owner == lightOwner_) ||
                light.lightForward != lightForward_ || firstLevel != firstLevel_;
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
                lightOwner_ = light.owner;
                lightForward_ = light.lightForward;
                firstLevel_ = firstLevel;
                hadLight_ = true;
            } catch (const std::exception&) {
                // An unrepresentable clip stack publishes no levels: its pages are
                // released and the light takes its fallback.
                stagedSlots_ = {};
                hadLight_ = false;
                if (CpuProfiler* profiler = context_->profiler)
                    profiler->recordCounter("shadow.virtual.clip.rejected", 1);
            }
        } else {
            hadLight_ = false;
        }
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
        vkCmdPushConstants(cmd, layoutHandle_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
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
            vkCmdPushConstants(cmd, self.layoutHandle_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                sizeof(work), &work);
            vkCmdDispatch(cmd, groups, 1, 1);
            between();
        };
        const auto finalize = [&](uint32_t counts, uint32_t blocks, uint32_t classes,
            uint32_t headerWord) {
            const FinalizePush push{ counts, blocks, classes, headerWord };
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, self.pipelines_[Finalize]);
            vkCmdPushConstants(cmd, self.layoutHandle_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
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
            // The dirty list: pending pages requested this frame.
            dispatch(Dirty, 0, layout.pageBlocks);
            finalize(layout.dirtyCounts, layout.pageBlocks, RequestClasses, HeaderDirty);
            dispatch(Dirty, 1, layout.pageBlocks);
            dispatch(Dirty, 2, 1);
            // M7.8.2 records the page raster here, before publication.
            dispatch(Publish, 0, (self.settings_.poolPages + 63u) / 64u);
            for (uint32_t level = levels; level-- > 0u;) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                    self.pipelines_[Propagate]);
                vkCmdPushConstants(cmd, self.layoutHandle_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                    sizeof(level), &level);
                vkCmdDispatch(cmd, PagesPerAxis * PagesPerAxis / 64u, 1, 1);
                between();
            }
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
            profiler->recordCounter("shadow.virtual.pool_pages", settings_.poolPages);
            profiler->recordCounter("shadow.virtual.clip.levels",
                stagedFrame_.directionalLevelCount);
        }
    }

} // namespace Iridium
