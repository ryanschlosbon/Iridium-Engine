#include "VulkanOutputFeature.h"

#include "VkContext.h"
#include "VulkanFrameScheduler.h"
#include "VulkanFrameTargets.h"
#include "VulkanFrameTelemetry.h"
#include "VulkanRenderGraphExecutor.h"
#include "VulkanResourceRegistry.h"
#include "profiling/CpuProfiler.h"
#include "renderer/color/ColorGrade.h"
#include "renderer/color/OutputOperator.h"

#include <array>
#include <span>

namespace Iridium {

    void VulkanOutputFeature::create(const VulkanFeatureContext& context) {
        context_ = &context;
        // M9c C5b: binding 7's fallback (never read: the grade bit is off).
        const std::array<float, Color::GradeShaderParameters::TexelCount * 4> zeros{};
        gradeFallback_ = context.resources.allocateTexture(TextureDesc{
            .width = Color::GradeShaderParameters::TexelCount, .height = 1, .format = TextureFormat::RGBA32_SFloat,
            .usageClass = TextureUsageClass::Sampled2D,
            .sampler = { .minFilter = FilterMode::Nearest, .magFilter = FilterMode::Nearest,
                .addressU = SamplerAddressMode::ClampToEdge,
                .addressV = SamplerAddressMode::ClampToEdge } },
            std::as_bytes(std::span(zeros)));
        const std::array<float, 4> zero{};
        gradeLookFallback_ = context.resources.allocateTexture(TextureDesc{
            .width = 1, .height = 1, .format = TextureFormat::RGBA32_SFloat,
            .usageClass = TextureUsageClass::Sampled2D,
            .sampler = { .minFilter = FilterMode::Nearest, .magFilter = FilterMode::Nearest,
                .addressU = SamplerAddressMode::ClampToEdge,
                .addressV = SamplerAddressMode::ClampToEdge } },
            std::as_bytes(std::span(zero)));
    }

    void VulkanOutputFeature::createPipelines(VkFormat outputFormat,
        bool hdr10Composition, VkFormat swapchainFormat) {
        outputPass_.init(context_->vk, context_->pipelineCache,
            context_->descriptors, outputFormat);
        if (hdr10Composition) {
            hdrEncodePass_.init(context_->vk, context_->pipelineCache,
                context_->descriptors, swapchainFormat);
        }
    }

    void VulkanOutputFeature::destroyPipelines() noexcept {
        hdrEncodePass_.cleanup();
        outputPass_.cleanup();
    }

    void VulkanOutputFeature::onGraphRebuilt(const VulkanProductionGraphIds& ids) {
        bloomHookPass_ = ids.bloomHook;
        outputTransformPass_ = ids.outputTransform;
        // M9c C7: the post chain's colour (motion-blurred when declared). A graph
        // image (TAA history or the blur's colour) is rebound per frame; without
        // either, binding 0 keeps the static lit-scene view.
        resolvedScene_ = ids.postSceneColor;
        taaActive_ = ids.taaResolve.isValid() || ids.motionBlur.isValid() ||
            ids.depthOfFieldGather.isValid();   // M9c C8
        exposureState_ = ids.exposureCurrent;
        bloomChain_ = ids.bloomChain;
        lensFlare_ = ids.lensFlareColor;   // M9c C9b
        hdr10EncodePass_ = ids.hdr10EncodePresent;
    }

    void VulkanOutputFeature::registerPasses(VulkanRenderGraphExecutor& graph) {
        // M1 exposes scene-linear color to a future bloom implementation
        // without paying for a disabled effect or changing resource versions.
        // M9.4: declared only without bloom (VulkanBloomFeature owns post.bloom).
        if (bloomHookPass_.isValid())
            graph.registerPass(bloomHookPass_, { this, &never, &executeNothing });
        // The transition range measures only output-transform's barriers;
        // the transform range opens inside the callback.
        // R4a: dynamic rendering; the executor's SampledRead/TransferSource
        // -> ColorAttachment barrier replaces the render pass's external
        // dependency.
        graph.registerPass(outputTransformPass_, { this, nullptr,
            &executeOutputTransform, "gpu.output.graph_transition",
            GpuRangePlacement::AroundBarriers, true });
        // R4a.final: dynamic rendering over the pass's planned swapchain
        // attachment (CLEAR opaque black, STORE). The swapchain is its only
        // write, so the flag adds no same-access re-barrier.
        if (hdr10EncodePass_.isValid()) {
            graph.registerPass(hdr10EncodePass_, { this, nullptr,
                &executeHdr10Encode, "gpu.output.hdr10_encode",
                GpuRangePlacement::AfterBarriers, true });
        }
    }

    void VulkanOutputFeature::onGraphReleased() {
        outputPass_.clearDescriptors();
        hdrEncodePass_.clearTargets();
    }

    void VulkanOutputFeature::destroy() noexcept {
        outputPass_.clearDescriptors();
        hdrEncodePass_.clearTargets();
        destroyPipelines();
        manualExposureEv_ = 0.0f;
        outputOperator_ = OutputTransformOperator::Aces2;
        lut_ = {};
        lutShape_ = {};
        // The resource registry destroyed the textures already (backend teardown).
        gradeFallback_ = {};
        gradeLut_ = {};
        gradeLookFallback_ = {};
        gradeLook_ = {};
        context_ = nullptr;
    }

    void VulkanOutputFeature::rebuildHdr10Targets() {
        hdrEncodePass_.rebuild(context_->frameTargets);
    }

    void VulkanOutputFeature::rebuildDescriptors() {
        if (VulkanTexturePayload* lut = context_->resources.textures().get(lut_);
            lut != nullptr && !lut->retired) {
            outputPass_.rebuildDescriptors(context_->frameTargets, lut->image.view,
                lut->sampler);
        }
        else {
            outputPass_.rebuildDescriptors(context_->frameTargets);
        }
        // Every slot now holds the current LUT.
        slotLutGeneration_.assign(context_->frameTargets.size(), lutGeneration_);
        slotLutShape_.assign(context_->frameTargets.size(), lutShape_);
        slotGradeGeneration_.assign(context_->frameTargets.size(), 0);
        slotGradeActive_.assign(context_->frameTargets.size(), 0);
        for (uint32_t slot = 0; slot < context_->frameTargets.size(); ++slot) bindGrade(slot);
    }

    void VulkanOutputFeature::bindGrade(uint32_t frameIndex) {
        VulkanTexturePayload* grade = context_->resources.textures().get(gradeLut_);
        const bool active = grade != nullptr && !grade->retired;
        if (!active) grade = context_->resources.textures().get(gradeFallback_);
        if (grade == nullptr) return;
        outputPass_.setSceneView(frameIndex, grade->image.view, grade->sampler, 7);
        VulkanTexturePayload* look = context_->resources.textures().get(gradeLook_);
        if (look == nullptr || look->retired)
            look = context_->resources.textures().get(gradeLookFallback_);
        if (look != nullptr)
            outputPass_.setSceneView(frameIndex, look->image.view, look->sampler, 8);
        slotGradeGeneration_[frameIndex] = gradeGeneration_;
        slotGradeActive_[frameIndex] = active ? 1 : 0;
    }

    void VulkanOutputFeature::setVolumeGrade(TextureHandle parameters, TextureHandle lut) {
        gradeLut_ = parameters;
        gradeLook_ = lut;
        ++gradeGeneration_;
    }

    void VulkanOutputFeature::setLut(TextureHandle lut, const OutputLutShape& shape) {
        // M9c C3: no descriptor rebuild here (that freed and rewrote the sets of
        // frames still in flight and needed a full drain). The slots update their
        // own LUT binding as they record (executeOutputTransform).
        lut_ = lut;
        lutShape_ = shape;
        ++lutGeneration_;
    }

    void VulkanOutputFeature::recordOutputTransform(const FrameInputs& inputs) {
        CpuScope outputRecordScope(context_->profiler,
            "cpu.render.record.output_transform");
        staged_ = inputs;
        context_->graph.drainRegisteredThrough(outputTransformPass_);
    }

    void VulkanOutputFeature::recordHdr10Encode(VkExtent2D swapchainExtent,
        float paperWhiteNits, float peakNits) {
        stagedSwapchainExtent_ = swapchainExtent;
        staged_.paperWhiteNits = paperWhiteNits;
        staged_.peakNits = peakNits;
        context_->graph.drainRegisteredThrough(hdr10EncodePass_);
    }

    bool VulkanOutputFeature::never(void*, const VulkanFrameRecordContext&) {
        return false;
    }

    void VulkanOutputFeature::executeNothing(void*, VulkanPassContext&) {}

    void VulkanOutputFeature::executeOutputTransform(void* owner,
        VulkanPassContext& context) {
        auto& self = *static_cast<VulkanOutputFeature*>(owner);
        const VulkanFeatureContext& shared = *self.context_;
        const uint32_t frameIndex = context.frame.frameIndex;
        VulkanGpuScope outputGpuScope(shared.scheduler, "gpu.output.transform");
        // M9c C3: this slot's LUT binding, when a newer LUT was published.
        if (frameIndex < self.slotLutGeneration_.size() &&
            self.slotLutGeneration_[frameIndex] != self.lutGeneration_) {
            if (VulkanTexturePayload* lut = shared.resources.textures().get(self.lut_);
                lut != nullptr && !lut->retired) {
                self.outputPass_.setSceneView(frameIndex, lut->image.view, lut->sampler, 1);
                self.slotLutGeneration_[frameIndex] = self.lutGeneration_;
                self.slotLutShape_[frameIndex] = self.lutShape_;
            }
        }
        // M9c C5b: this slot's volume grade, when a newer one was published.
        if (frameIndex < self.slotGradeGeneration_.size() &&
            self.slotGradeGeneration_[frameIndex] != self.gradeGeneration_)
            self.bindGrade(frameIndex);
        const VkExtent2D extent = shared.frameTargets.extent();
        // M9.2: this frame's resolved scene colour (TAA history parity/view set).
        if (self.taaActive_)
            self.outputPass_.setSceneView(frameIndex,
                context.graph.image(frameIndex, self.resolvedScene_).view,
                shared.frameTargets.sampler());
        // M9.5: this frame's adapted exposure (History parity/view set).
        const bool autoExposure = self.exposureState_.isValid();
        if (autoExposure)
            self.outputPass_.setExposureBuffer(frameIndex,
                context.graph.buffer(frameIndex, self.exposureState_).buffer);
        // M9.4: this frame's bloom chain (level 0 through the lod-0 sampler).
        const bool bloom = self.bloomChain_.isValid();
        if (bloom)
            self.outputPass_.setSceneView(frameIndex,
                context.graph.image(frameIndex, self.bloomChain_).view,
                shared.frameTargets.sampler(), 6);
        // M9c C9b: this frame's lens flare (binding 9).
        const bool flare = self.lensFlare_.isValid() && self.staged_.lensFlare;
        if (flare)
            self.outputPass_.setSceneView(frameIndex,
                context.graph.image(frameIndex, self.lensFlare_).view,
                shared.frameTargets.sampler(), 9);
        // M9c C9: the lens variant's parameters (inactive with every effect off).
        const Lens::ShaderParameters lens = Lens::shaderParameters(self.staged_.lensEffects,
            self.staged_.physicalLens, self.staged_.tanHalfFovX, self.staged_.tanHalfFovY,
            extent.width, extent.height, self.staged_.ditherFrame, flare);
        VulkanRenderingOverrides rendering{};
        rendering.renderArea = { { 0, 0 }, extent };
        context.beginRendering(rendering);
        if (self.staged_.calibrationPattern.active) {
            // M9d D2c: the pattern alone, in absolute nits; nothing of the scene.
            self.outputPass_.recordCalibration(context.commandBuffer, extent,
                static_cast<uint32_t>(self.staged_.transport), self.staged_.paperWhiteNits,
                self.staged_.calibrationPattern);
        }
        else
        self.outputPass_.record(context.commandBuffer, frameIndex, extent,
            self.manualExposureEv_,
            // M9c C4: every baked operator samples the LUT exactly as ACES 2 (shader
            // operator 0); the table holds the operator.
            Color::bakesToOutputLut(self.outputOperator_) ? 0u
                : static_cast<uint32_t>(self.outputOperator_),
            static_cast<uint32_t>(self.staged_.transport),
            self.staged_.paperWhiteNits, self.staged_.peakNits,
            self.staged_.selectionOutline, self.gridOverlay_,
            self.staged_.motionVectorView, autoExposure,
            { bloom, self.staged_.bloomIntensity, self.staged_.bloomAdditive },
            frameIndex < self.slotLutShape_.size() ? self.slotLutShape_[frameIndex]
                : self.lutShape_,
            frameIndex < self.slotGradeActive_.size() && self.slotGradeActive_[frameIndex] != 0,
            // M9c C6: SDR codes are dithered here; HDR10 in its encode pass.
            self.staged_.transport == Color::OutputTransport::SdrSrgb
                ? self.staged_.ditherStrength : 0.0f,
            self.staged_.ditherFrame, &lens);
        context.endRendering();
        if (shared.telemetry.collecting()) {
            shared.telemetry.recordPipelineBind(pipelineIdentity(
                FixedPipelineIdentity::OutputTransform));
            shared.telemetry.recordDraw(shared.telemetry.counters().drawOutput, 1);
        }
    }

    void VulkanOutputFeature::executeHdr10Encode(void* owner,
        VulkanPassContext& context) {
        auto& self = *static_cast<VulkanOutputFeature*>(owner);
        const VulkanFeatureContext& shared = *self.context_;
        VulkanRenderingOverrides rendering{};
        rendering.renderArea.extent = self.stagedSwapchainExtent_;
        context.beginRendering(rendering);
        self.hdrEncodePass_.record(context.commandBuffer, context.frame.frameIndex,
            self.stagedSwapchainExtent_, self.staged_.paperWhiteNits,
            // M9d D2c: a calibration pattern must reach the screen unclamped, so the
            // real peak can be found above the one the output is built for.
            self.staged_.calibrationPattern.active ? DisplayCalibrationPattern::MaximumNits
                : self.staged_.peakNits,
            self.staged_.ditherStrength, self.staged_.ditherFrame);
        context.endRendering();
        if (shared.telemetry.collecting()) {
            shared.telemetry.recordPipelineBind(pipelineIdentity(
                FixedPipelineIdentity::OutputTransform));
            shared.telemetry.recordDraw(shared.telemetry.counters().drawOutput, 1);
        }
    }

} // namespace Iridium
