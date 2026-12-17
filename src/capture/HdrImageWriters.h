#pragma once

// M9c C2 (D-C2b): HDR screenshot files written from a display-linear HDR
// final-output capture (FrameCaptureColorDomain::DisplayLinearHdr, RGBA32F,
// values relative to paper white in the transport's primaries: linear Rec.709
// for scRGB, linear Rec.2020 for HDR10 before its PQ pass).
//
//  - JPEG XR (.jxr) through the Windows Imaging Component: 64bppRGBAHalf,
//    scRGB convention (linear Rec.709 primaries, 1.0 = 80 nits, values may be
//    negative or above 1), lossless. The Windows HDR screenshot format.
//  - PNG (.png), 16-bit RGB, Rec.2020 primaries, SMPTE ST 2084 PQ (absolute
//    nits), with cICP (9/16/0/1), mDCV and cLLI per the PNG Third Edition.
//    In-repo encoder: stored deflate blocks, no compression library.
//
// The writers write exactly the path given (the capture artifact layer gives
// them temporary names and renames on commit) and are deterministic: the same
// capture and encoding give the same bytes.

#include "core/types/FrameCapture.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Iridium {

    struct CaptureArtifactMetadata;

    // --capture-format values. The PFM is always written (it is the hashed
    // primary image); the others are written beside it for HDR captures.
    enum class CaptureImageFormat : uint8_t {
        Pfm,
        JpegXrScRgb,
        PngPq,
    };

    [[nodiscard]] std::string_view captureImageFormatName(CaptureImageFormat format) noexcept;
    [[nodiscard]] std::string_view captureImageFormatExtension(CaptureImageFormat format) noexcept;
    [[nodiscard]] std::optional<CaptureImageFormat> parseCaptureImageFormat(
        std::string_view name) noexcept;

    enum class HdrPrimaries : uint8_t {
        Rec709,
        Rec2020,
    };

    [[nodiscard]] std::string_view hdrPrimariesName(HdrPrimaries primaries) noexcept;

    // scRGB: 1.0 = 80 cd/m2 (IEC 61966-2-2).
    inline constexpr double ScRgbNitsPerUnit = 80.0;

    // What a DisplayLinearHdr capture's values mean.
    struct HdrOutputEncoding {
        HdrPrimaries primaries = HdrPrimaries::Rec709;
        double paperWhiteNits = 203.0;
        double peakNits = 1000.0;
    };

    // The encoding of a DisplayLinearHdr capture from its run metadata: the
    // primaries from displayProfile and outputTransfer (scRGB: linear
    // Rec.709; HDR10: Rec.2100 PQ, whose intermediate target is linear
    // Rec.2020), paperWhiteNits and peakNits. Throws std::invalid_argument
    // when the fields do not name one HDR transport consistently or the
    // luminances are not positive and finite.
    [[nodiscard]] HdrOutputEncoding hdrOutputEncodingFromMetadata(
        const CaptureArtifactMetadata& metadata);

    // Linear RGB primaries conversion (D65 both; the Rec.2020 -> Rec.709
    // matrix is the renderer's, the other is its exact inverse).
    [[nodiscard]] std::array<double, 3> convertHdrPrimaries(
        const std::array<double, 3>& rgb, HdrPrimaries from, HdrPrimaries to) noexcept;

    // One paper-white-relative pixel to absolute nits in `target` primaries.
    [[nodiscard]] std::array<double, 3> displayLinearToAbsoluteNits(
        const std::array<double, 3>& paperWhiteRelative,
        const HdrOutputEncoding& encoding, HdrPrimaries target) noexcept;

    // The whole capture as absolute nits, RGB float, top-left row order.
    // Throws std::invalid_argument unless the capture is DisplayLinearHdr
    // RGBA32F with valid storage.
    [[nodiscard]] std::vector<float> captureToAbsoluteNits(const FrameCapture& capture,
        const HdrOutputEncoding& encoding, HdrPrimaries target);

    // Content light level of the encoded image (CTA-861.3 style): MaxCLL is
    // the largest per-pixel max(R,G,B), MaxFALL the image average of
    // per-pixel max(R,G,B), in nits of the file's primaries, after the
    // file's range limits (negative maxima count as 0).
    struct HdrImageSummary {
        HdrPrimaries primaries = HdrPrimaries::Rec2020;
        double maxCllNits = 0.0;
        double maxFallNits = 0.0;
        // Nonfinite input samples, written as 0.
        uint64_t nonfiniteSamples = 0;
        // Samples outside the file's range (PNG-PQ: below 0 or above
        // 10000 nits), clamped.
        uint64_t clampedSamples = 0;
    };

    // Whether this build can write and read JPEG XR (Windows only).
    [[nodiscard]] bool jpegXrSupported() noexcept;

    // Throws std::invalid_argument for an unsuitable capture and
    // std::runtime_error on I/O or WIC failure (with the HRESULT), or when
    // JPEG XR is unsupported on this platform.
    HdrImageSummary writeFrameCaptureJpegXr(const std::filesystem::path& path,
        const FrameCapture& capture, const HdrOutputEncoding& encoding);
    HdrImageSummary writeFrameCapturePngPq(const std::filesystem::path& path,
        const FrameCapture& capture, const HdrOutputEncoding& encoding);

    // M9c C3: an 8-bit RGB PNG (sRGB chunk) of a display-encoded SDR capture
    // (Rgba8Srgb or Bgra8Srgb; alpha is dropped), same in-repo encoder.
    // Throws std::invalid_argument for an unsuitable capture and
    // std::runtime_error on I/O failure.
    void writeFrameCaptureSrgbPng(const std::filesystem::path& path,
        const FrameCapture& capture);

    // PNG-PQ code value of an absolute luminance (0..65535, clamped).
    [[nodiscard]] uint16_t pngPqCodeFromNits(double nits) noexcept;

    // IEEE 754 binary16, round to nearest even (overflow to infinity).
    [[nodiscard]] uint16_t floatToHalfBits(float value) noexcept;
    [[nodiscard]] float halfBitsToFloat(uint16_t bits) noexcept;

    // Decodes a JPEG XR file through WIC as 64bppRGBAHalf (evidence checks
    // and tests). sourcePixelFormatHalfRgba is false when WIC had to convert.
    struct JpegXrHalfImage {
        uint32_t width = 0;
        uint32_t height = 0;
        bool sourcePixelFormatHalfRgba = false;
        // Top-left row order, RGBA binary16 bits.
        std::vector<uint16_t> rgbaHalf;
    };
    [[nodiscard]] JpegXrHalfImage readJpegXrHalf(const std::filesystem::path& path);

} // namespace Iridium
