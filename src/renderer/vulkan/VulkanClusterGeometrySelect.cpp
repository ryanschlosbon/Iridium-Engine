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

// M8: the main view's cluster selection and raster.

namespace Iridium {

    using namespace ClusterGeometryDetail;

    std::span<const uint32_t> VulkanClusterGeometryFeature::plan(uint32_t frame,
        const OpaqueSubmission& submission, const VulkanIndirectScene& scene,
        VkDescriptorSet globalSet, VkExtent2D extent) {
        plannedFrame_ = UINT32_MAX;
        itemCount_ = 0;
        totalChunks_ = 0;
        traversalSteps_ = 0;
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
        statistics_.culledNodes = counters->culledNodes;
        counters->culledNodes = 0;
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
        Item* items = clusterBuffers_ ? static_cast<Item*>(items_[frame].mapped) : nullptr;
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
            if (items == nullptr) {
                // The first clustered primitive this run: its buffers.
                ensureClusterBuffers();
                items = static_cast<Item*>(items_[frame].mapped);
            }
            items[itemCount_++] = {
                .primitiveIndex = entry,
                .firstChunk = totalChunks_,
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
            totalChunks_ += chunks;
            traversalSteps_ = traversalSteps(traversalSteps_, resolved.hierarchyDepth);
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
        const bool latePasses = reselectPass_.isValid() && lateRasterPass_.isValid() &&
            depth_.isValid();
        // M8b.2: nothing is created until something needs it. The pyramids
        // serve cluster work (their binding is in the cluster sets) and the
        // indexed culler's occlusion; the pixel buffer and the marks serve
        // cluster work only.
        if (itemCount_ != 0u || (latePasses && settings_.indexedOcclusion))
            ensurePyramids(extent);
        if (itemCount_ != 0u) {
            ensurePixels(extent);
            ensureMarks(totalChunks_);
        }
        // M8b.8: frozen culling replays the last frame before the freeze: the
        // pyramids keep their roles and the occlusion state stays as it was.
        if (!cullingFrozen_) {
            currentPyramid_ ^= 1u;
            occlusionThisFrame_ = settings_.occlusion && itemCount_ != 0 && latePasses;
            // M8.5b: the indexed culler's occlusion needs the pyramid too.
            pyramidThisFrame_ = latePasses &&
                (occlusionThisFrame_ || settings_.indexedOcclusion);
            pyramidHistoryValid_ = pyramidThisFrame_ && turnsSinceCut_ != 0u &&
                pyramids_[currentPyramid_ ^ 1u].builtSerial + 1u == serial_;
            historyValid_ = occlusionThisFrame_ && pyramidHistoryValid_;
        }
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
                (settings_.traversal ? 4u : 0u) |
                // M8b.8: the compute rasterizer's routing assumes the culling
                // view is the camera (small, unclipped clusters): none while
                // culling is frozen.
                (softwareActive_ && !cullingFrozen_ ? 8u : 0u),
            .softwareCapacity = softwareCapacity_,
            .softwarePixels = settings_.softwareTrianglePixels,
            .viewportWidth = extent_.width,
            .markChunks = markChunks_,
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

    void VulkanClusterGeometryFeature::bindCompute(VkCommandBuffer cmd, uint32_t frame,
        VkDescriptorSet set) {
        const VkDescriptorSet gpuSceneSet = context_->gpuScene.descriptorSets()[frame];
        // The selection culls with the culling view (M8b.8); it is the camera's
        // own uniforms unless culling is frozen.
        const VkDescriptorSet viewSet = cullingSet_ != VK_NULL_HANDLE ? cullingSet_ : globalSet_;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0u, 1u,
            &viewSet, 0u, nullptr);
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

        // M8b.2: no cluster is marked yet. Only the part of each plane this
        // frame's chunks use is cleared, and both passes' block counts.
        {
            VkBufferMemoryBarrier clear = bufferBarrier(marks_, kShaderReadWrite,
                VK_ACCESS_TRANSFER_WRITE_BIT);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &clear, 0, nullptr);
            const VkDeviceSize blockBytes = static_cast<VkDeviceSize>(markChunks_ / 1024u) *
                5u * 2u * sizeof(uint32_t);
            vkCmdFillBuffer(cmd, marks_.buffer, 0, blockBytes, 0u);
            for (uint32_t plane = 0; plane < 4u; ++plane) {
                vkCmdFillBuffer(cmd, marks_.buffer, blockBytes +
                        static_cast<VkDeviceSize>(plane) * markChunks_ * 2u * sizeof(uint32_t),
                    static_cast<VkDeviceSize>(totalChunks_) * 2u * sizeof(uint32_t), 0u);
            }
            clear = bufferBarrier(marks_, VK_ACCESS_TRANSFER_WRITE_BIT, kShaderReadWrite);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1, &clear, 0, nullptr);
        }

        bindCompute(cmd, frame, sets_[frame]);
        Parameters push = parameters(0);
        const VkBufferMemoryBarrier countersReady = bufferBarrier(counters_[frame],
            VK_ACCESS_SHADER_WRITE_BIT, kShaderReadWrite);
        if (settings_.traversal) {
            // Walk each primitive's hierarchy: seed the roots, then a fixed
            // number of steps, each sized on the GPU from the queue the
            // previous step filled.
            push.totalChunks = settings_.queueCapacity;
            vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seedPipeline_);
            vkCmdDispatch(cmd, (itemCount_ + 63u) / 64u, 1u, 1u);
            for (uint32_t step = 0; step < traversalSteps_; ++step) {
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
        recordCompact(cmd, frame, 0u);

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

    // M8b.2: the pass's lists from the selection's marks, in (work item,
    // cluster) order: the marks counted per block, the finalize pass (each
    // block's first slot, the list sizes and the draw arguments), then the
    // entries written. The caller's selection has bound the compute sets.
    void VulkanClusterGeometryFeature::recordCompact(VkCommandBuffer cmd, uint32_t frame,
        uint32_t pass) {
        const uint32_t blocks = (totalChunks_ + 1023u) / 1024u;
        const std::array ready{
            bufferBarrier(marks_, kShaderReadWrite, kShaderReadWrite),
            bufferBarrier(counters_[frame], VK_ACCESS_SHADER_WRITE_BIT, kShaderReadWrite),
        };
        const auto sync = [&] {
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                static_cast<uint32_t>(ready.size()), ready.data(), 0, nullptr);
        };
        Parameters push = parameters(0);
        sync();
        push.mode = pass;
        vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compactPipeline_);
        vkCmdDispatch(cmd, blocks, 1u, 1u);
        sync();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, finalizePipeline_);
        vkCmdDispatch(cmd, 1u, 1u, 1u);
        sync();
        push.mode = 2u | pass;
        vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compactPipeline_);
        vkCmdDispatch(cmd, blocks, 1u, 1u);
        // The callers' pushes follow from parameters() again.
        push = parameters(0);
        vkCmdPushConstants(cmd, layout_, kFeatureStages, 0u, sizeof(push), &push);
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
        // The rasterizer draws with the camera, not the culling view.
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0u, 1u,
            &globalSet_, 0u, nullptr);
        vkCmdDispatchIndirect(cmd, counters_[frame].buffer,
            offsetof(Counters, softwareDispatch) + pass * 3u * sizeof(uint32_t));
        if (cullingSet_ != VK_NULL_HANDLE) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0u, 1u,
                &cullingSet_, 0u, nullptr);
        }
        pixelsUnmerged_ |= 1u << pass;
        const VkBufferMemoryBarrier after = bufferBarrier(pixels_, kShaderReadWrite,
            kShaderReadWrite);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
            0, 0, nullptr, 1, &after, 0, nullptr);
    }

    // After the first raster pass: builds this frame's pyramid from its depth
    // (the executor has made the depth readable), then retests the clusters
    // the first pass found occluded and writes the late draws' arguments.
    void VulkanClusterGeometryFeature::recordReselect(VkCommandBuffer cmd, uint32_t frame) {
        // (The select pass is skipped on frames without cluster work.)
        ensurePyramidLayouts(cmd);
        // M8b.8: frozen culling keeps the pyramids of the frozen view.
        if (!cullingFrozen_) {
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
        }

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

        recordCompact(cmd, frame, 1u);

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

} // namespace Iridium
