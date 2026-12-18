#pragma once

// M7R R3c.2: the single scene-linear -> display output transform as a feature
// owner. Owns the output-transform pass and pipeline, the HDR10 encode pass,
// the ACES 2 LUT binding, the manual exposure and output operator, and the
// viewport grid overlay. Registers "bloom-hook" (always skipped; declared
// only without M9.4 bloom), "output-transform" and, for HDR10 composition,
// "hdr10-encode-present". With bloom it composites the chain (binding 6). The swapchain, transport selection and paper-white
// and peak luminance stay with the backend (they also drive the swapchain
// metadata and the editor bridge's display colour) and are staged per frame.

#include "renderer/color/OutputTransformConfig.h"
#include "renderer/rhi/IRenderBackend.h"
#include "renderer/rhi/ViewportGridOverlay.h"

#include "VulkanFeatureContext.h"
#include "VulkanHdrEncodePass.h"
#include "VulkanOutputPass.h"
#include "VulkanRenderGraphExecutor.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace Iridium {

    class VulkanOutputFeature final : public IVulkanFeature {
    public:
        struct FrameInputs {
            Color::OutputTransport transport = Color::OutputTransport::SdrSrgb;
            float paperWhiteNits = 203.0f;
            float peakNits = 1000.0f;
            bool selectionOutline = false;
            bool motionVectorView = false;   // M9.1 debug view
            // M9.4 (read only when the graph declares bloom).
            float bloomIntensity = 0.0f;
            bool bloomAdditive = false;
            // M9c C6: final-output dither (0: off) and its pattern's frame.
            float ditherStrength = 0.0f;
            uint32_t ditherFrame = 0;
            // M9c C9: lens effects (volumes applied), the camera's natural vignette
            // and the view's field of view; inactive: the default output shader.
            LensEffectsSettings lensEffects{};
            PhysicalLensInputs physicalLens{};
            float tanHalfFovX = 1.0f;
            float tanHalfFovY = 1.0f;
            // M9c C9b: composite the lens flare (binding 9; read only when declared).
            bool lensFlare = false;
            // M9d D2c: a calibration pattern replaces the transform while active.
            DisplayCalibrationPattern calibrationPattern{};
        };

        VulkanOutputFeature() = default;
        VulkanOutputFeature(const VulkanOutputFeature&) = delete;
        VulkanOutputFeature& operator=(const VulkanOutputFeature&) = delete;

        // Settings (persist across frames).
        void configure(float manualExposureEv, OutputTransformOperator op) noexcept {
            manualExposureEv_ = manualExposureEv;
            outputOperator_ = op;
        }
        void setManualExposure(float manualExposureEv) noexcept {
            manualExposureEv_ = manualExposureEv;
        }
        [[nodiscard]] float manualExposure() const noexcept { return manualExposureEv_; }
        void setGridOverlay(const ViewportGridOverlay& overlay) noexcept {
            gridOverlay_ = overlay;
        }
        [[nodiscard]] OutputTransformOperator outputOperator() const noexcept {
            return outputOperator_;
        }
        // The caller has validated the LUT and drained the frames in flight.
        void setLut(TextureHandle lut, const OutputLutShape& shape);
        // M9c C5b: the volume grade parameters (TexelCount x 1 RGBA32F), or none, and
        // (C5c) its look LUT atlas (RGBA32F size^2 x size), or none. Like the LUT, each
        // slot rebinds them when it next records.
        void setVolumeGrade(TextureHandle parameters, TextureHandle lut);
        // M9.5: the state buffer bound when no adapted exposure exists
        // (before rebuildDescriptors; VulkanExposureFeature owns it).
        void setExposureFallback(VkBuffer buffer) noexcept {
            outputPass_.setExposureFallback(buffer);
        }

        // IVulkanFeature
        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds& ids) override;
        void registerPasses(VulkanRenderGraphExecutor& graph) override;
        void onGraphReleased() override;
        void destroy() noexcept override;

        // Transport-dependent pipelines (init and transport changes).
        void createPipelines(VkFormat outputFormat, bool hdr10Composition,
            VkFormat swapchainFormat);
        void destroyPipelines() noexcept;
        // After the frame targets are rebuilt.
        void rebuildHdr10Targets();
        void rebuildDescriptors();

        // Drain points (submitOutputPass / submitUIPass).
        void recordOutputTransform(const FrameInputs& inputs);
        void recordHdr10Encode(VkExtent2D swapchainExtent, float paperWhiteNits,
            float peakNits);

    private:
        static bool never(void* owner, const VulkanFrameRecordContext& frame);
        static void executeNothing(void* owner, VulkanPassContext& context);
        static void executeOutputTransform(void* owner, VulkanPassContext& context);
        static void executeHdr10Encode(void* owner, VulkanPassContext& context);

        const VulkanFeatureContext* context_ = nullptr;
        VulkanOutputPass outputPass_;
        VulkanHdrEncodePass hdrEncodePass_;
        RenderGraph::PassId bloomHookPass_{};
        RenderGraph::PassId outputTransformPass_{};
        RenderGraph::GraphResourceId resolvedScene_{};   // M9.2
        bool taaActive_ = false;
        RenderGraph::GraphResourceId exposureState_{};   // M9.5 (auto only)
        RenderGraph::GraphResourceId bloomChain_{};      // M9.4 (bloom only)
        RenderGraph::GraphResourceId lensFlare_{};       // M9c C9b (flare only)
        RenderGraph::PassId hdr10EncodePass_{};
        float manualExposureEv_ = 0.0f;
        OutputTransformOperator outputOperator_ = OutputTransformOperator::Aces2;
        ViewportGridOverlay gridOverlay_{};
        TextureHandle lut_{};
        // M9c C3: a LUT change bumps the generation; each frame slot rewrites its
        // own LUT binding when it next records (its previous use has completed),
        // so publishing a LUT never drains the frames in flight.
        uint64_t lutGeneration_ = 0;
        std::vector<uint64_t> slotLutGeneration_;
        // The shape travels with the binding: a slot pushes the shape of the
        // LUT it has bound.
        OutputLutShape lutShape_{};
        std::vector<OutputLutShape> slotLutShape_;
        // M9c C5b: binding 7. The fallback (zeros, TexelCount x 1) keeps the descriptor valid
        // while no volume grade is set; the shader skips the grade then.
        TextureHandle gradeFallback_{};
        TextureHandle gradeLut_{};
        // M9c C5c: binding 8, with a 1 x 1 fallback (the shader skips a LUT of size < 2).
        TextureHandle gradeLookFallback_{};
        TextureHandle gradeLook_{};
        uint64_t gradeGeneration_ = 0;
        std::vector<uint64_t> slotGradeGeneration_;
        std::vector<uint8_t> slotGradeActive_;
        void bindGrade(uint32_t frameIndex);

        // Staged for the frame's callbacks (see VulkanFeatureContext.h).
        FrameInputs staged_{};
        VkExtent2D stagedSwapchainExtent_{};
    };

} // namespace Iridium
