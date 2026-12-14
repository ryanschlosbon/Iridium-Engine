#pragma once

// M9c C3: "Save Screenshot" (the editor's File menu and viewport toolbar). The
// frame orchestrator asks the backend for the display output of a frame that
// renders the scene view, with the live display settings, then converts and
// writes it on a background task:
//   - HDR transports (scRGB, HDR10): JPEG XR scRGB (Windows) and a PNG with
//     PQ/BT.2020 cICP (capture/HdrImageWriters);
//   - SDR: an 8-bit sRGB PNG;
//   - always a JSON sidecar with the display settings it was rendered with.
// Files go to <project root>/out/screenshots/ (gitignored) named
// iridium-<local date and time>-<transport>.*
//
// Main thread only, except the writer task. Idle frames do nothing: no
// backend call, no allocation.

#include "core/tasks/TaskSystem.h"
#include "core/types/FrameCapture.h"
#include "renderer/rhi/OutputScreenshot.h"
#include "renderer/rhi/RenderBackendConfig.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Iridium {

    class IRenderBackend;

    // What the sidecar records besides the backend's display state.
    struct OutputScreenshotSettings {
        OutputTransformOperator outputOperator = OutputTransformOperator::Aces2;
        ExposureMode exposureMode = ExposureMode::Auto;
        double manualExposureEv = 0.0;
        AntiAliasingMode antiAliasing = AntiAliasingMode::None;
        bool bloom = false;
        uint64_t applicationFrameIndex = 0;
    };

    struct OutputScreenshotResult {
        bool succeeded = false;
        // The written files (images first, then the sidecar).
        std::vector<std::filesystem::path> files;
        // One line for the log and stdout.
        std::string message;
    };

    // --- Pure helpers (unit-tested) ---
    [[nodiscard]] std::string_view outputScreenshotTransportName(
        Color::OutputTransport transport) noexcept;
    // "iridium-YYYYMMDD-HHMMSS-mmm-<transport>" for a local time.
    [[nodiscard]] std::string outputScreenshotStem(
        std::chrono::system_clock::time_point time, Color::OutputTransport transport);
    // The pixels as a capture the writers accept: SDR stays 8-bit sRGB
    // (DisplayEncodedSdr); FP16 widens to RGBA32F (DisplayLinearHdr).
    [[nodiscard]] FrameCapture outputScreenshotCapture(const OutputScreenshotImage& image);
    // Writes `capture` (outputScreenshotCapture of `image`; image.pixels is
    // not read) as the image files and the sidecar `<stem>.json` into
    // `directory` (created when missing). Throws on failure.
    [[nodiscard]] OutputScreenshotResult writeOutputScreenshot(
        const std::filesystem::path& directory, const std::string& stem,
        const OutputScreenshotImage& image, const FrameCapture& capture,
        const OutputScreenshotSettings& settings);

    class OutputScreenshots final {
    public:
        // Frames a request may wait for the scene view before it is dropped
        // (the scene viewport is hidden).
        static constexpr uint32_t SceneViewWaitFrames = 600;

        OutputScreenshots(Tasks::TaskSystem& tasks, std::filesystem::path directory);
        OutputScreenshots(const OutputScreenshots&) = delete;
        OutputScreenshots& operator=(const OutputScreenshots&) = delete;
        // The writer must be finished (finish(), or the task system shut down).
        ~OutputScreenshots() = default;

        [[nodiscard]] const std::filesystem::path& directory() const noexcept {
            return directory_;
        }
        // Queues one screenshot of the next scene-view frame. Returns false
        // (with a reason) while one is still being taken or written.
        bool request(std::string& diagnostic);
        [[nodiscard]] bool idle() const noexcept { return phase_ == Phase::Idle; }

        // In the open frame, before submitFrame: a queued request asks the
        // backend for this frame's output when the frame renders the scene
        // view (not the asset preview).
        void onFrameOpen(IRenderBackend& backend, bool sceneView,
            const OutputScreenshotSettings& settings);
        // Each frame after endFrame: starts the writer once the pixels are
        // ready, frees them once read, and returns the outcome once.
        [[nodiscard]] std::optional<OutputScreenshotResult> poll(IRenderBackend& backend);
        // Run end, before the task system shuts down: waits for a running
        // writer; drops a screenshot whose frame has not completed.
        [[nodiscard]] std::optional<OutputScreenshotResult> finish(IRenderBackend& backend);

    private:
        enum class Phase : uint8_t {
            Idle,
            Queued,      // waiting for a scene-view frame
            Requested,   // the backend reads it back
            Writing,     // the writer task owns the pixels
        };

        class WriteTask final : public Tasks::TaskSet {
        public:
            WriteTask() noexcept
                : TaskSet(Tasks::TaskPriority::Background, 1, 1, "screenshot.write") {}
            std::filesystem::path directory;
            std::string stem;
            OutputScreenshotImage image{};
            OutputScreenshotSettings settings{};
            OutputScreenshotResult result{};
            // Set once the pixels have been converted (they may be released).
            std::atomic<bool> pixelsRead{ false };

        private:
            void execute(Tasks::TaskRange range, uint32_t threadIndex) override;
        };

        [[nodiscard]] OutputScreenshotResult completeWrite(IRenderBackend& backend);

        Tasks::TaskSystem& tasks_;
        std::filesystem::path directory_;
        Phase phase_ = Phase::Idle;
        uint64_t nextRequestId_ = 1;
        uint64_t requestId_ = 0;
        uint32_t queuedFrames_ = 0;
        bool pixelsReleased_ = false;
        std::optional<OutputScreenshotResult> refused_;
        OutputScreenshotSettings settings_{};
        WriteTask writer_;
    };

} // namespace Iridium
