#include "app/OutputScreenshots.h"

#include "capture/HdrImageWriters.h"
#include "core/BuildInfo.h"
#include "renderer/rhi/IRenderBackend.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace Iridium {

    namespace {
        [[nodiscard]] const char* pixelFormatName(OutputScreenshotPixelFormat format) noexcept {
            switch (format) {
            case OutputScreenshotPixelFormat::Rgba8Srgb: return "rgba8_srgb";
            case OutputScreenshotPixelFormat::Bgra8Srgb: return "bgra8_srgb";
            case OutputScreenshotPixelFormat::Rgba16Float: return "rgba16_float";
            }
            return "unknown";
        }

        [[nodiscard]] const char* operatorName(OutputTransformOperator value) noexcept {
            switch (value) {
            case OutputTransformOperator::Aces2: return "aces2";
            case OutputTransformOperator::IridiumNeutral: return "iridium_neutral";
            case OutputTransformOperator::AgX: return "agx";
            case OutputTransformOperator::KhronosPbrNeutral: return "khronos_pbr_neutral";
            case OutputTransformOperator::AcesFittedLegacy: return "aces_fitted_legacy";
            case OutputTransformOperator::IdentityClampDiagnostic:
                return "identity_clamp_diagnostic";
            }
            return "unknown";
        }

        [[nodiscard]] bool hdrTransport(Color::OutputTransport transport) noexcept {
            return transport == Color::OutputTransport::ScRgb ||
                transport == Color::OutputTransport::Hdr10Pq;
        }

        void writeTextFile(const std::filesystem::path& path, const std::string& text) {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            output.write(text.data(), std::streamsize(text.size()));
            output.flush();
            if (!output)
                throw std::runtime_error("Failed to write " + path.generic_string());
        }
    }

    std::string_view outputScreenshotTransportName(Color::OutputTransport transport) noexcept {
        switch (transport) {
        case Color::OutputTransport::SdrSrgb: return "sdr";
        case Color::OutputTransport::ScRgb: return "scrgb";
        case Color::OutputTransport::Hdr10Pq: return "hdr10";
        case Color::OutputTransport::Automatic: return "automatic";
        }
        return "unknown";
    }

    std::string outputScreenshotStem(std::chrono::system_clock::time_point time,
        Color::OutputTransport transport) {
        const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
        std::tm local{};
#if defined(_WIN32)
        localtime_s(&local, &seconds);
#else
        localtime_r(&seconds, &local);
#endif
        const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
            time.time_since_epoch()).count() % 1000;
        char text[64]{};
        std::snprintf(text, sizeof(text), "iridium-%04d%02d%02d-%02d%02d%02d-%03d-",
            local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
            local.tm_min, local.tm_sec, static_cast<int>(milliseconds < 0
                ? milliseconds + 1000 : milliseconds));
        return std::string(text) + std::string(outputScreenshotTransportName(transport));
    }

    FrameCapture outputScreenshotCapture(const OutputScreenshotImage& image) {
        const size_t pixelCount = size_t(image.width) * image.height;
        if (image.width == 0 || image.height == 0 ||
            image.pixels.size() < pixelCount * image.bytesPerPixel())
            throw std::invalid_argument("The screenshot has no complete pixels.");
        FrameCapture capture{};
        capture.captureId = image.requestId;
        capture.width = image.width;
        capture.height = image.height;
        if (image.format == OutputScreenshotPixelFormat::Rgba16Float) {
            capture.pixelFormat = FrameCapturePixelFormat::Rgba32Float;
            capture.colorDomain = FrameCaptureColorDomain::DisplayLinearHdr;
            capture.rowPitchBytes = image.width * 16u;
            capture.pixels.resize(pixelCount * 16u);
            for (size_t pixel = 0; pixel < pixelCount; ++pixel) {
                uint16_t half[4]{};
                std::memcpy(half, image.pixels.data() + pixel * 8u, sizeof(half));
                const float rgba[4] = { halfBitsToFloat(half[0]), halfBitsToFloat(half[1]),
                    halfBitsToFloat(half[2]), halfBitsToFloat(half[3]) };
                std::memcpy(capture.pixels.data() + pixel * 16u, rgba, sizeof(rgba));
            }
        }
        else {
            capture.pixelFormat = image.format == OutputScreenshotPixelFormat::Rgba8Srgb
                ? FrameCapturePixelFormat::Rgba8Srgb : FrameCapturePixelFormat::Bgra8Srgb;
            capture.colorDomain = FrameCaptureColorDomain::DisplayEncodedSdr;
            capture.rowPitchBytes = image.width * 4u;
            capture.pixels.assign(image.pixels.begin(),
                image.pixels.begin() + std::ptrdiff_t(pixelCount * 4u));
        }
        return capture;
    }

    OutputScreenshotResult writeOutputScreenshot(const std::filesystem::path& directory,
        const std::string& stem, const OutputScreenshotImage& image,
        const FrameCapture& capture, const OutputScreenshotSettings& settings) {
        if (capture.width != image.width || capture.height != image.height)
            throw std::invalid_argument("The screenshot capture does not match its image.");
        std::filesystem::create_directories(directory);
        OutputScreenshotResult result{};
        nlohmann::ordered_json sidecar{
            { "schema", "iridium.screenshot.v1" },
            { "image", { { "width", image.width }, { "height", image.height },
                { "source_pixel_format", pixelFormatName(image.format) },
                { "content", "display output before the editor UI (scene viewport)" } } },
            { "display", {
                { "transport", outputScreenshotTransportName(image.transport) },
                { "paper_white_nits", image.paperWhiteNits },
                { "peak_nits", image.peakNits } } },
            { "exposure", {
                { "mode", settings.exposureMode == ExposureMode::Auto ? "auto" : "manual" },
                { "manual_ev", settings.manualExposureEv } } },
            { "output_operator", operatorName(settings.outputOperator) },
            { "anti_aliasing", settings.antiAliasing == AntiAliasingMode::Taa ? "taa" : "none" },
            { "bloom", settings.bloom },
            { "application_frame_index", settings.applicationFrameIndex },
            { "build", { { "configuration", BuildInfo::configuration() },
                { "source_commit", BuildInfo::sourceCommit() } } },
        };
        nlohmann::ordered_json files = nlohmann::ordered_json::array();
        if (hdrTransport(image.transport)) {
            const HdrOutputEncoding encoding{
                .primaries = image.transport == Color::OutputTransport::ScRgb
                    ? HdrPrimaries::Rec709 : HdrPrimaries::Rec2020,
                .paperWhiteNits = image.paperWhiteNits,
                .peakNits = image.peakNits,
            };
            sidecar["display"]["capture_primaries"] =
                std::string(hdrPrimariesName(encoding.primaries));
            const auto summarize = [](const HdrImageSummary& summary) {
                return nlohmann::ordered_json{
                    { "primaries", std::string(hdrPrimariesName(summary.primaries)) },
                    { "max_cll_nits", summary.maxCllNits },
                    { "max_fall_nits", summary.maxFallNits },
                    { "nonfinite_samples", summary.nonfiniteSamples },
                    { "clamped_samples", summary.clampedSamples } };
            };
            if (jpegXrSupported()) {
                const std::filesystem::path path = directory / (stem + ".jxr");
                const HdrImageSummary summary = writeFrameCaptureJpegXr(path, capture, encoding);
                result.files.push_back(path);
                files.push_back({ { "file", path.filename().generic_string() },
                    { "format", "jpeg-xr scRGB (linear Rec.709, 1.0 = 80 nits)" },
                    { "summary", summarize(summary) } });
            }
            const std::filesystem::path path = directory / (stem + ".png");
            const HdrImageSummary summary = writeFrameCapturePngPq(path, capture, encoding);
            result.files.push_back(path);
            files.push_back({ { "file", path.filename().generic_string() },
                { "format", "png 16-bit BT.2020 PQ (cICP 9/16/0/1)" },
                { "summary", summarize(summary) } });
        }
        else {
            const std::filesystem::path path = directory / (stem + ".png");
            writeFrameCaptureSrgbPng(path, capture);
            result.files.push_back(path);
            files.push_back({ { "file", path.filename().generic_string() },
                { "format", "png 8-bit sRGB" } });
        }
        sidecar["files"] = std::move(files);
        const std::filesystem::path sidecarPath = directory / (stem + ".json");
        writeTextFile(sidecarPath, sidecar.dump(2) + "\n");
        result.files.push_back(sidecarPath);
        result.succeeded = true;
        result.message = "Screenshot saved: " + result.files.front().generic_string();
        for (size_t index = 1; index + 1 < result.files.size(); ++index)
            result.message += ", " + result.files[index].filename().generic_string();
        return result;
    }

    // --------------------------------------------------------------------

    OutputScreenshots::OutputScreenshots(Tasks::TaskSystem& tasks,
        std::filesystem::path directory)
        : tasks_(tasks), directory_(std::move(directory)) {}

    bool OutputScreenshots::request(std::string& diagnostic) {
        if (phase_ != Phase::Idle) {
            diagnostic = "A screenshot is still being taken.";
            return false;
        }
        phase_ = Phase::Queued;
        queuedFrames_ = 0;
        return true;
    }

    void OutputScreenshots::onFrameOpen(IRenderBackend& backend, bool sceneView,
        const OutputScreenshotSettings& settings) {
        if (phase_ != Phase::Queued || !sceneView) return;
        std::string diagnostic;
        requestId_ = nextRequestId_++;
        if (!backend.requestOutputScreenshot(requestId_, diagnostic)) {
            // Reported by the next poll.
            phase_ = Phase::Idle;
            requestId_ = 0;
            refused_ = OutputScreenshotResult{ .succeeded = false,
                .message = "Screenshot failed: " + diagnostic };
            return;
        }
        settings_ = settings;
        phase_ = Phase::Requested;
    }

    std::optional<OutputScreenshotResult> OutputScreenshots::poll(IRenderBackend& backend) {
        switch (phase_) {
        case Phase::Idle:
            // A request the backend refused in onFrameOpen.
            if (refused_) {
                std::optional<OutputScreenshotResult> result = std::move(refused_);
                refused_.reset();
                return result;
            }
            return std::nullopt;
        case Phase::Queued:
            if (++queuedFrames_ < SceneViewWaitFrames) return std::nullopt;
            phase_ = Phase::Idle;
            return OutputScreenshotResult{ .succeeded = false,
                .message = "Screenshot cancelled: the scene viewport is not being rendered "
                    "(show the Viewport panel)." };
        case Phase::Requested: {
            std::optional<OutputScreenshotImage> image = backend.takeOutputScreenshot();
            if (!image) return std::nullopt;
            if (image->failure != nullptr) {
                backend.releaseOutputScreenshot(requestId_);
                phase_ = Phase::Idle;
                requestId_ = 0;
                return OutputScreenshotResult{ .succeeded = false,
                    .message = std::string("Screenshot failed: ") + image->failure };
            }
            writer_.directory = directory_;
            writer_.stem = outputScreenshotStem(std::chrono::system_clock::now(),
                image->transport);
            writer_.image = *image;
            writer_.settings = settings_;
            writer_.result = {};
            writer_.pixelsRead.store(false, std::memory_order_relaxed);
            pixelsReleased_ = false;
            phase_ = Phase::Writing;
            tasks_.submit(writer_);
            return std::nullopt;
        }
        case Phase::Writing:
            if (!pixelsReleased_ && writer_.pixelsRead.load(std::memory_order_acquire)) {
                backend.releaseOutputScreenshot(requestId_);
                pixelsReleased_ = true;
            }
            if (!writer_.isComplete()) return std::nullopt;
            return completeWrite(backend);
        }
        return std::nullopt;
    }

    std::optional<OutputScreenshotResult> OutputScreenshots::finish(IRenderBackend& backend) {
        switch (phase_) {
        case Phase::Idle:
            return poll(backend);
        case Phase::Queued:
            phase_ = Phase::Idle;
            return OutputScreenshotResult{ .succeeded = false,
                .message = "Screenshot cancelled: the run ended before a scene frame." };
        case Phase::Requested:
            if (std::optional<OutputScreenshotResult> result = poll(backend);
                result || phase_ != Phase::Writing) {
                if (!result) {
                    backend.releaseOutputScreenshot(requestId_);
                    phase_ = Phase::Idle;
                    requestId_ = 0;
                    return OutputScreenshotResult{ .succeeded = false,
                        .message = "Screenshot dropped: the run ended before its frame "
                            "completed." };
                }
                return result;
            }
            [[fallthrough]];
        case Phase::Writing:
            tasks_.wait(writer_);
            return completeWrite(backend);
        }
        return std::nullopt;
    }

    OutputScreenshotResult OutputScreenshots::completeWrite(IRenderBackend& backend) {
        if (!pixelsReleased_) backend.releaseOutputScreenshot(requestId_);
        pixelsReleased_ = true;
        phase_ = Phase::Idle;
        requestId_ = 0;
        OutputScreenshotResult result = std::move(writer_.result);
        writer_.result = {};
        writer_.image = {};
        if (writer_.wasCancelled())
            result = { .succeeded = false,
                .message = "Screenshot cancelled: the engine is shutting down." };
        return result;
    }

    void OutputScreenshots::WriteTask::execute(Tasks::TaskRange, uint32_t) {
        try {
            // The backend's pixels are read only here; the main thread
            // releases them while the files are written.
            const FrameCapture capture = outputScreenshotCapture(image);
            image.pixels = {};
            pixelsRead.store(true, std::memory_order_release);
            result = writeOutputScreenshot(directory, stem, image, capture, settings);
        }
        catch (const std::exception& error) {
            pixelsRead.store(true, std::memory_order_release);
            result = { .succeeded = false,
                .message = std::string("Screenshot failed: ") + error.what() };
        }
    }

} // namespace Iridium
