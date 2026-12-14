#pragma once

// M9c C3: product screenshots of the display output (IRenderBackend::
// requestOutputScreenshot). A reader of the "final-capture-hook" pass
// (VulkanFinalOutputReader), so it copies `output` before the UI pass, as the
// scene viewport shows it: 8-bit sRGB for SDR, FP16 display-linear for scRGB
// and HDR10 (before the PQ encode).
//
// Lifecycle of one screenshot (one at a time):
//   request   between frames or in the open frame: armed for the next
//             final-capture drain point;
//   record    in that frame's final-capture-hook pass: allocates a
//             host-visible readback buffer for the current extent and format
//             and copies the output into it;
//   retire    when that frame slot's fence has completed (onFrameSlotRetired,
//             at a later beginFrame; nothing waits) the pixels are ready;
//   take      hands the mapped pixels out (any thread may read them);
//   release   frees the buffer.
// Nothing is allocated or recorded on frames without a request: the pass's
// activity callback asks `wanted`, which is a state compare.

#include "renderer/rhi/OutputScreenshot.h"
#include "VulkanFeatureContext.h"
#include "VulkanHookPasses.h"
#include "VulkanResourceAllocator.h"

#include <cstdint>
#include <optional>
#include <string>

namespace Iridium {

    class VulkanScreenshotFeature final : public IVulkanFeature {
    public:
        VulkanScreenshotFeature() = default;
        VulkanScreenshotFeature(const VulkanScreenshotFeature&) = delete;
        VulkanScreenshotFeature& operator=(const VulkanScreenshotFeature&) = delete;

        // IVulkanFeature (no passes of its own).
        void create(const VulkanFeatureContext& context) override;
        void onGraphRebuilt(const VulkanProductionGraphIds&) override {}
        void registerPasses(VulkanRenderGraphExecutor&) override {}
        void onFrameSlotRetired(uint32_t frameIndex) override;
        void destroy() noexcept override;

        // The final-capture-hook reader to register with VulkanHookPasses.
        [[nodiscard]] VulkanFinalOutputReader reader() noexcept;

        // The display state of the frame being recorded (submitOutputPass,
        // before the final-capture drain point).
        void stageOutput(Color::OutputTransport transport, float paperWhiteNits,
            float peakNits) noexcept {
            stagedTransport_ = transport;
            stagedPaperWhiteNits_ = paperWhiteNits;
            stagedPeakNits_ = peakNits;
        }

        [[nodiscard]] bool request(uint64_t requestId, std::string& diagnostic);
        [[nodiscard]] std::optional<OutputScreenshotImage> take();
        void release(uint64_t requestId) noexcept;

    private:
        enum class State : uint8_t {
            Idle,
            Armed,      // requested; recorded at the next final-capture drain
            Recorded,   // copy recorded in `slot_`, fence not yet seen
            Ready,      // fence completed; pixels readable
            Taken,      // handed out until release
        };

        static bool wanted(const void* owner);
        static void record(void* owner, VkCommandBuffer commandBuffer,
            const VulkanCaptureHookPayload& source);
        void recordCopy(VkCommandBuffer commandBuffer,
            const VulkanCaptureHookPayload& source);
        void freeReadback() noexcept;

        const VulkanFeatureContext* context_ = nullptr;
        State state_ = State::Idle;
        uint64_t requestId_ = 0;
        uint32_t slot_ = 0;
        bool releaseOnRetire_ = false;
        VulkanBufferResource readback_{};
        OutputScreenshotImage image_{};
        Color::OutputTransport stagedTransport_ = Color::OutputTransport::SdrSrgb;
        float stagedPaperWhiteNits_ = 203.0f;
        float stagedPeakNits_ = 1000.0f;
    };

} // namespace Iridium
