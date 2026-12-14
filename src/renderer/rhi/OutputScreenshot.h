#pragma once

// M9c C3: screenshots of the display output (product feature, the editor's
// File > Save Screenshot command). The backend reads back the display output
// of one submitted frame before the UI pass, exactly as the scene viewport
// shows it, and hands the pixels out once that frame's GPU work has completed
// (no frame drain). The application converts and writes them off the frame.
// Qualification captures keep their own path (the harness extension).

#include "renderer/color/OutputTransformConfig.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace Iridium {

    enum class OutputScreenshotPixelFormat : uint8_t {
        // 8-bit display-encoded sRGB (the SDR transport's output target).
        Rgba8Srgb,
        Bgra8Srgb,
        // Binary16 RGBA, display-linear relative to paper white, in the
        // transport's primaries (scRGB: linear Rec.709; HDR10: linear
        // Rec.2020, before the PQ encode).
        Rgba16Float,
    };

    // A completed screenshot. `pixels` (tightly packed rows, top-left first)
    // stays valid until releaseOutputScreenshot(requestId); it may be read
    // from any thread in the meantime.
    struct OutputScreenshotImage {
        uint64_t requestId = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        OutputScreenshotPixelFormat format = OutputScreenshotPixelFormat::Rgba8Srgb;
        // The display state the frame was recorded with.
        Color::OutputTransport transport = Color::OutputTransport::SdrSrgb;
        float paperWhiteNits = 203.0f;
        float peakNits = 1000.0f;
        std::span<const std::byte> pixels;
        // Non-null when the readback could not be recorded (no pixels).
        const char* failure = nullptr;

        [[nodiscard]] constexpr uint32_t bytesPerPixel() const noexcept {
            return format == OutputScreenshotPixelFormat::Rgba16Float ? 8u : 4u;
        }
    };

} // namespace Iridium
