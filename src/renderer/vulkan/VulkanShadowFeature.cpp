#include "VulkanShadowFeature.h"
#include "VulkanClusterGeometryFeature.h"

#include "VulkanExtensionHooks.h"
#include "VulkanFrameTelemetry.h"
#include "VulkanGpuSceneState.h"
#include "VulkanMeshLayouts.h"
#include "VulkanResourceRegistry.h"
#include "VulkanUploadContext.h"
#include "renderer/lighting/DirectionalShadow.h"
#include "profiling/CpuProfiler.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace Iridium {

    namespace {
        constexpr auto kClusterCasters =
            VulkanClusterGeometryFeature::ShadowSetKind::Directional;
    }

    void VulkanShadowFeature::create(const VulkanFeatureContext& context) {
        context_ = &context;
        map_.init(context.device, context.pipelineCache, context.allocator, context.uploads,
            context.descriptors, context.resources.textureTable().materialViewLayout(),
            context.resources.textureTable().samplerLayout(),
            context.meshLayouts.getGpuSceneSetLayout(), resolution_);
        culler_.init(setup_.services, IndirectViewKind::DirectionalShadow,
            createIndirectViewPipeline(context.device, context.pipelineCache,
                IndirectViewKind::DirectionalShadow, map_.renderSetLayout(),
                context.meshLayouts.getGpuSceneSetLayout(), setup_.indirectLayout),
            setup_.indirectLayout,
            activeIndirectOracle(context.extensions,
                VulkanIndirectOracleView::DirectionalShadow));
        culler_.resize(512u, context.frameOpen);
    }

    void VulkanShadowFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
        compactPass_ = ids.directionalIndirect.compact;
        drawPass_ = ids.shadowDirectional;
    }

    void VulkanShadowFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
        // R3b.7: the compute -> indirect barrier is the executor's, at
        // "shadow.directional".
        graph.registerPass(compactPass_, { this, &compactActive, &executeCompact });
        // R4a: dynamic rendering per cascade layer. The executor moves the
        // whole cascade array SampledRead -> DepthAttachmentWrite (contents
        // kept: layers not rendered this frame stay valid) and the next
        // reader moves it back.
        graph.registerPass(drawPass_, { this, &drawActive, &executeDraw,
            "gpu.shadow.directional", GpuRangePlacement::AfterBarriers, true });
    }

    void VulkanShadowFeature::destroy() noexcept {
        if (context_ != nullptr) culler_.destroy(context_->device);
        map_.cleanup();
        context_ = nullptr;
    }

    void VulkanShadowFeature::growIndirectCapacity(uint32_t primitiveCapacity) {
        if (primitiveCapacity > culler_.primitiveCapacity())
            culler_.resize(primitiveCapacity, context_->frameOpen);
    }

    void VulkanShadowFeature::submit(const ShadowCasterSubmission& casters,
        std::span<const DirectionalShadowFramePacket> shadows) {
        const uint32_t frameIndex = context_->scheduler.currentFrameIndex();
        map_.updateFrame(frameIndex, shadows);
        stagedShadows_ = shadows;
        stagedCompact_ = false;
        stagedClusterSelect_ = false;
        stagedDraw_ = false;
        const bool hasUpdates = std::any_of(shadows.begin(), shadows.end(),
            [](const DirectionalShadowFramePacket& shadow) {
                return shadow.updateMask != 0u;
            });
        if (!hasUpdates) {
            // Both passes are skipped.
            context_->graph.drainRegisteredThrough(drawPass_);
            return;
        }
        for (const DirectionalShadowFramePacket& shadow : shadows)
            if (shadow.resolution != map_.resolution())
                throw std::invalid_argument(
                    "Directional shadow packet resolution does not match storage");

        CpuScope recordScope(context_->profiler, "cpu.render.record.shadow.directional");
        const VulkanIndirectScene scene = context_->gpuScene.indirectScene(frameIndex);
        resolveCasters(scene, casters, GpuSceneConsumerShadow, *scratch_);
        // M8.7: clustered primitives leave the indexed caster list and are
        // drawn per cascade as selected clusters (cluster casters).
        std::span<const uint32_t> indexedCasters = casters.gpuScenePrimitiveIndices;
        if (clusterGeometry_ != nullptr && clusterGeometry_->shadowCastersEnabled()) {
            std::array<VulkanClusterGeometryFeature::ShadowView,
                kDirectionalShadowLayerCount> views{};
            uint32_t viewCount = 0;
            for (const DirectionalShadowFramePacket& shadow : shadows) {
                for (uint32_t cascade = 0; cascade < kDirectionalShadowCascadeCount;
                        ++cascade) {
                    if ((shadow.updateMask & (1u << cascade)) == 0u ||
                        viewCount == views.size()) continue;
                    const DirectionalShadowCascade& source = shadow.plan.cascades[cascade];
                    auto& view = views[viewCount++];
                    std::memcpy(view.worldToClip, &source.worldToShadowClip,
                        sizeof(view.worldToClip));
                    view.worldUnitsPerTexel = source.worldUnitsPerTexel;
                    view.key = shadow.shadowIndex * kDirectionalShadowCascadeCount + cascade;
                    view.softwareResolution = map_.resolution();
                }
            }
            indexedCasters = clusterGeometry_->planShadowCasters(kClusterCasters, frameIndex,
                casters.gpuScenePrimitiveIndices, scene,
                std::span(views.data(), viewCount));
            if (clusterGeometry_->shadowWork(kClusterCasters, frameIndex)) {
                std::erase_if(scratch_->casters, [&](const VulkanResolvedCaster& caster) {
                    return caster.gpuScenePrimitiveIndex != InvalidGpuSceneIndex &&
                        clusterGeometry_->clustered(scene, caster.gpuScenePrimitiveIndex);
                });
            }
        }
        // R3b.7: compaction is its own pass ("shadow.directional.compact").
        auto& counters = context_->telemetry.counters();
        stagedIndirectValid_ = culler_.plan({
            .primitiveIndices = indexedCasters,
            .membershipRevision = casters.membershipRevision,
            .lodErrorThreshold = settings_.lodErrorThreshold,
            .lodMaximumLevel = settings_.lodMaximumLevel,
            .forceDirectGBufferReference = settings_.forceDirectGBufferReference,
            .forceDirectShadowReference = settings_.forceDirectShadowReference,
            .scene = scene,
            .assets = vulkanIndirectAssets(*context_),
        }, directionalShadowWork(shadows), frameIndex);
        counters.shadowDirectionalIndirectFallbackReason =
            static_cast<uint32_t>(culler_.fallbackReason());
        if (culler_.membershipCacheHit())
            counters.shadowDirectionalMembershipCacheHit = 1u;
        stagedCompact_ = stagedIndirectValid_;
        stagedClusterSelect_ = clusterGeometry_ != nullptr &&
            clusterGeometry_->shadowWork(kClusterCasters, frameIndex);
        stagedDraw_ = true;
        context_->graph.drainRegisteredThrough(drawPass_);
    }

    bool VulkanShadowFeature::compactActive(void* owner, const VulkanFrameRecordContext&) {
        const auto& self = *static_cast<const VulkanShadowFeature*>(owner);
        return self.stagedCompact_ || self.stagedClusterSelect_;
    }

    void VulkanShadowFeature::executeCompact(void* owner, VulkanPassContext& context) {
        auto& self = *static_cast<VulkanShadowFeature*>(owner);
        const uint32_t frame = context.frame.frameIndex;
        if (self.stagedCompact_) {
            self.context_->telemetry.counters().dispatchRecorded +=
                self.culler_.recordCompaction(context.commandBuffer, frame, {
                    .set0 = self.map_.renderDescriptor(frame),
                    .gpuScene = self.context_->gpuScene.descriptorSets()[frame],
                });
        }
        // M8.7: every updated cascade's cluster selection.
        if (self.stagedClusterSelect_)
            self.clusterGeometry_->recordShadowSelect(kClusterCasters,
                context.commandBuffer, frame);
    }

    bool VulkanShadowFeature::drawActive(void* owner, const VulkanFrameRecordContext&) {
        return static_cast<const VulkanShadowFeature*>(owner)->stagedDraw_;
    }

    void VulkanShadowFeature::executeDraw(void* owner, VulkanPassContext& context) {
        auto& self = *static_cast<VulkanShadowFeature*>(owner);
        const VulkanFeatureContext& feature = *self.context_;
        VulkanCasterScratch& scratch = *self.scratch_;
        const VkCommandBuffer cmd = context.commandBuffer;
        const uint32_t frameIndex = context.frame.frameIndex;
        const bool indirectValid = self.stagedIndirectValid_;
        VulkanFrameTelemetry& telemetry = feature.telemetry;
        auto& counters = telemetry.counters();
        IVulkanIndirectOracle* const shadowOracle = activeIndirectOracle(
            feature.extensions, VulkanIndirectOracleView::DirectionalShadow);
        counters.shadowDirectionalDirectFallback =
            static_cast<uint64_t>(std::count_if(
                scratch.casters.begin(), scratch.casters.end(),
                [indirectValid](const VulkanResolvedCaster& caster) {
                    return !indirectValid || caster.gpuScenePrimitiveIndex ==
                        InvalidGpuSceneIndex;
                }));
        const VkPipelineLayout layout = self.map_.pipelineLayout();
        const VkDescriptorSet shadowSet = self.map_.renderDescriptor(frameIndex);

        for (const DirectionalShadowFramePacket& shadow : self.stagedShadows_) {
            scratch.visibility.resize(scratch.casters.size());
            for (size_t casterIndex = 0;
                casterIndex < scratch.casters.size(); ++casterIndex) {
                const VulkanResolvedCaster& caster = scratch.casters[casterIndex];
                const bool requiresCpuVisibility =
                    shadowOracle != nullptr || !indirectValid ||
                    caster.gpuScenePrimitiveIndex == InvalidGpuSceneIndex;
                if (!requiresCpuVisibility) {
                    scratch.visibility[casterIndex] = 0u;
                    continue;
                }
                const uint32_t visibleMask = directionalShadowCasterCascadeMask(
                    shadow.plan, caster.boundsSphereCenterWorld,
                    caster.boundsSphereRadiusWorld, shadow.updateMask);
                scratch.visibility[casterIndex] = static_cast<uint8_t>(visibleMask);
                if (telemetry.collecting()) {
                    counters.shadowDirectionalCastersTested +=
                        std::popcount(shadow.updateMask);
                    counters.shadowDirectionalCastersCulled +=
                        std::popcount(shadow.updateMask & ~visibleMask);
                }
            }
            for (uint32_t cascade = 0;
                cascade < kDirectionalShadowCascadeCount; ++cascade) {
                if ((shadow.updateMask & (1u << cascade)) == 0u) continue;
                // M8.7 candidate: the cascade's software-rasterized casters,
                // in compute before its rendering scope.
                if (self.stagedClusterSelect_)
                    self.clusterGeometry_->recordShadowSoftware(kClusterCasters, cmd,
                        frameIndex, shadow.shadowIndex * kDirectionalShadowCascadeCount + cascade,
                        VulkanDirectionalShadowMap::DepthBiasConstant,
                        VulkanDirectionalShadowMap::DepthBiasSlope);
                VulkanRenderingOverrides rendering{};
                rendering.depthView = self.map_.cascadeView(shadow.shadowIndex, cascade);
                context.beginRendering(rendering);
                self.map_.setCascadeState(cmd);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                    layout, 0, 1, &shadowSet, 0, nullptr);
                const uint32_t layer = shadow.shadowIndex *
                    kDirectionalShadowCascadeCount + cascade;
                const uint8_t cascadeBit = static_cast<uint8_t>(1u << cascade);
                bool materialDescriptorsBound = false;
                if (indirectValid) {
                    vkCmdBindDescriptorSets(cmd,
                        VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                        3u, 1u, &feature.gpuScene.descriptorSets()[frameIndex],
                        0u, nullptr);
                    if (self.culler_.anyAlphaMaskedBin()) {
                        feature.resources.bindMaterialDescriptors(cmd, frameIndex, layout);
                        materialDescriptorsBound = true;
                    }
                    const uint32_t workIndex = self.culler_.workIndex(layer);
                    counters.shadowDirectionalIndirectBins +=
                        self.culler_.recordDraws(cmd, frameIndex, workIndex, {
                            .layout = layout,
                            .owner = &self.map_,
                            .pipeline = [](const void* owner, bool alphaMasked,
                                bool doubleSided) {
                                return static_cast<const VulkanDirectionalShadowMap*>(
                                    owner)->pipeline(alphaMasked, doubleSided, true);
                            },
                            .pushSlotWord = true,
                            .slotWord = layer,
                        });
                    if (shadowOracle != nullptr) {
                        const DensityLodContext lodContext{
                            shadow.plan.cascades[cascade].worldUnitsPerTexel,
                            self.settings_.lodErrorThreshold };
                        self.culler_.emitExpectations(*shadowOracle,
                            frameIndex, workIndex, scratch.casters,
                            scratch.visibility, cascadeBit,
                            densityLodMetric(lodContext));
                        recordIndirectOracleDraws(feature, scratch, cascadeBit,
                            counters.drawShadowDirectional,
                            counters.shadowDirectionalIndirectCommands,
                            counters.drawShadowDirectionalAlphaMask);
                    }
                }
                recordShadowDirectDraws(feature, cmd, frameIndex, scratch, {
                    .layout = layout,
                    .pipelineOwner = &self.map_,
                    .pipeline = [](const void* owner, bool alphaMasked,
                        bool doubleSided) {
                        return static_cast<const VulkanDirectionalShadowMap*>(
                            owner)->pipeline(alphaMasked, doubleSided);
                    },
                    .slotWord = layer,
                    .visibilityBit = cascadeBit,
                    .indirectValid = indirectValid,
                    .drawCounter = &counters.drawShadowDirectional,
                    .alphaMaskCounter = &counters.drawShadowDirectionalAlphaMask,
                }, materialDescriptorsBound);
                // M8.7: this cascade's cluster casters, last (they bind their
                // own layout).
                if (self.stagedClusterSelect_)
                    self.clusterGeometry_->recordShadowView(kClusterCasters, cmd,
                        frameIndex, layer);
                context.endRendering();
            }
        }
    }

} // namespace Iridium
