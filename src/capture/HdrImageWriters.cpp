#include "capture/HdrImageWriters.h"

#include "capture/CaptureArtifact.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

namespace Iridium {

    namespace {

        using Matrix3 = std::array<std::array<double, 3>, 3>;

        // Linear Rec.2020 to linear Rec.709 (D65): the renderer's matrix
        // (renderer/color/SceneColor.cpp, output.frag).
        constexpr Matrix3 Rec2020ToRec709{ {
            { 1.6604910021, -0.5876411388, -0.0728498633 },
            { -0.1245504745, 1.1328998971, -0.0083494226 },
            { -0.0181507634, -0.1005788980, 1.1187296614 },
        } };

        [[nodiscard]] constexpr Matrix3 inverse(const Matrix3& m) {
            const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
            const double c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2];
            const double c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
            const double determinant = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
            const double s = 1.0 / determinant;
            return { {
                { c00 * s, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * s,
                    (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * s },
                { c01 * s, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * s,
                    (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * s },
                { c02 * s, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * s,
                    (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * s },
            } };
        }

        constexpr Matrix3 Rec709ToRec2020 = inverse(Rec2020ToRec709);

        [[nodiscard]] std::array<double, 3> multiply(const Matrix3& m,
            const std::array<double, 3>& v) noexcept {
            return {
                m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2],
                m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
                m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2],
            };
        }

        [[nodiscard]] double encodeSt2084(double nits) noexcept {
            constexpr double m1 = 2610.0 / 16384.0;
            constexpr double m2 = 2523.0 / 32.0;
            constexpr double c1 = 3424.0 / 4096.0;
            constexpr double c2 = 2413.0 / 128.0;
            constexpr double c3 = 2392.0 / 128.0;
            const double normalized = std::clamp(nits / 10000.0, 0.0, 1.0);
            const double powered = std::pow(normalized, m1);
            return std::pow((c1 + c2 * powered) / (1.0 + c3 * powered), m2);
        }

        void requireDisplayLinearHdr(const FrameCapture& capture) {
            if (capture.pixelFormat != FrameCapturePixelFormat::Rgba32Float ||
                capture.colorDomain != FrameCaptureColorDomain::DisplayLinearHdr) {
                throw std::invalid_argument(
                    "HDR image output requires a display-linear HDR RGBA32 float capture.");
            }
            if (capture.width == 0 || capture.height == 0 ||
                capture.width > 0x7fffffffu || capture.height > 0x7fffffffu) {
                throw std::invalid_argument("HDR image dimensions are invalid.");
            }
            const uint64_t minimumPitch = uint64_t(capture.width) * 4u * sizeof(float);
            if (capture.rowPitchBytes < minimumPitch ||
                capture.pixels.size() < uint64_t(capture.rowPitchBytes) * capture.height) {
                throw std::invalid_argument("HDR capture pixel storage is truncated.");
            }
        }

        void requireEncoding(const HdrOutputEncoding& encoding) {
            if (!std::isfinite(encoding.paperWhiteNits) || encoding.paperWhiteNits <= 0.0 ||
                !std::isfinite(encoding.peakNits) || encoding.peakNits <= 0.0) {
                throw std::invalid_argument(
                    "HDR output encoding requires positive finite paper white and peak.");
            }
        }

        // Paper-white-relative RGB of pixel (x, y); nonfinite samples become
        // 0 and are counted.
        [[nodiscard]] std::array<double, 3> capturePixel(const FrameCapture& capture,
            uint32_t x, uint32_t y, uint64_t& nonfinite) noexcept {
            const std::byte* pixel = capture.pixels.data() +
                size_t(y) * capture.rowPitchBytes + size_t(x) * 4u * sizeof(float);
            std::array<double, 3> rgb{};
            for (size_t channel = 0; channel < 3; ++channel) {
                float value = 0.0f;
                std::memcpy(&value, pixel + channel * sizeof(float), sizeof(float));
                if (!std::isfinite(value)) {
                    ++nonfinite;
                    value = 0.0f;
                }
                rgb[channel] = value;
            }
            return rgb;
        }

        // --- PNG ---------------------------------------------------------------

        struct Crc32Table {
            std::array<uint32_t, 256> values{};
            constexpr Crc32Table() {
                for (uint32_t n = 0; n < 256; ++n) {
                    uint32_t c = n;
                    for (int k = 0; k < 8; ++k)
                        c = (c & 1u) ? 0xedb88320u ^ (c >> 1u) : c >> 1u;
                    values[n] = c;
                }
            }
        };
        constexpr Crc32Table Crc32{};

        [[nodiscard]] uint32_t crc32Update(uint32_t crc, const uint8_t* data,
            size_t size) noexcept {
            for (size_t index = 0; index < size; ++index)
                crc = Crc32.values[(crc ^ data[index]) & 0xffu] ^ (crc >> 8u);
            return crc;
        }

        void appendBigEndian32(std::vector<uint8_t>& out, uint32_t value) {
            out.push_back(uint8_t(value >> 24u));
            out.push_back(uint8_t(value >> 16u));
            out.push_back(uint8_t(value >> 8u));
            out.push_back(uint8_t(value));
        }

        void appendBigEndian16(std::vector<uint8_t>& out, uint16_t value) {
            out.push_back(uint8_t(value >> 8u));
            out.push_back(uint8_t(value));
        }

        void writeChunk(std::ostream& output, const char (&type)[5],
            const uint8_t* data, size_t size) {
            if (size > 0x7fffffffu)
                throw std::runtime_error("PNG chunk is too large.");
            std::vector<uint8_t> header;
            appendBigEndian32(header, uint32_t(size));
            header.insert(header.end(), type, type + 4);
            uint32_t crc = crc32Update(0xffffffffu,
                reinterpret_cast<const uint8_t*>(type), 4);
            crc = crc32Update(crc, data, size) ^ 0xffffffffu;
            std::vector<uint8_t> trailer;
            appendBigEndian32(trailer, crc);
            output.write(reinterpret_cast<const char*>(header.data()),
                std::streamsize(header.size()));
            if (size != 0)
                output.write(reinterpret_cast<const char*>(data), std::streamsize(size));
            output.write(reinterpret_cast<const char*>(trailer.data()),
                std::streamsize(trailer.size()));
        }

        // A zlib stream (RFC 1950) of stored deflate blocks (RFC 1951 BTYPE
        // 00, at most 65535 bytes each) and its Adler-32.
        class StoredZlibWriter {
        public:
            explicit StoredZlibWriter(size_t expectedBytes) {
                stream_.reserve(expectedBytes + expectedBytes / 65535u * 5u + 16u);
                // CMF 0x78 (deflate, 32 KiB window), FLG 0x01 (FLEVEL 0, no
                // dictionary): 0x7801 is a multiple of 31.
                stream_.push_back(0x78);
                stream_.push_back(0x01);
                block_.reserve(MaximumBlock);
            }

            void append(const uint8_t* data, size_t size) {
                while (size != 0) {
                    if (block_.size() == MaximumBlock) flushBlock(false);
                    const size_t take = std::min(size, MaximumBlock - block_.size());
                    adler(data, take);
                    block_.insert(block_.end(), data, data + take);
                    data += take;
                    size -= take;
                }
            }

            [[nodiscard]] std::vector<uint8_t> finish() {
                flushBlock(true);
                appendBigEndian32(stream_, (s2_ << 16u) | s1_);
                return std::move(stream_);
            }

        private:
            static constexpr size_t MaximumBlock = 65535u;

            void adler(const uint8_t* data, size_t size) noexcept {
                constexpr uint32_t Modulus = 65521u;
                while (size != 0) {
                    // 5552: the largest run whose sums cannot overflow 32 bits.
                    const size_t run = std::min<size_t>(size, 5552u);
                    for (size_t index = 0; index < run; ++index) {
                        s1_ += data[index];
                        s2_ += s1_;
                    }
                    s1_ %= Modulus;
                    s2_ %= Modulus;
                    data += run;
                    size -= run;
                }
            }

            void flushBlock(bool final) {
                const uint16_t length = uint16_t(block_.size());
                stream_.push_back(final ? 0x01 : 0x00); // BFINAL, BTYPE 00
                // LEN and NLEN are little-endian (RFC 1951 3.1.1).
                stream_.push_back(uint8_t(length));
                stream_.push_back(uint8_t(length >> 8u));
                stream_.push_back(uint8_t(~length));
                stream_.push_back(uint8_t(uint16_t(~length) >> 8u));
                stream_.insert(stream_.end(), block_.begin(), block_.end());
                block_.clear();
            }

            std::vector<uint8_t> stream_;
            std::vector<uint8_t> block_;
            uint32_t s1_ = 1;
            uint32_t s2_ = 0;
        };

        [[nodiscard]] uint16_t chromaticity(double value) noexcept {
            return uint16_t(std::lround(value / 0.00002));
        }

        [[nodiscard]] uint32_t luminanceCode(double nits) noexcept {
            const double code = std::round(std::clamp(nits, 0.0, 400000.0) / 0.0001);
            return uint32_t(code);
        }

        [[nodiscard]] std::ofstream openBinaryOutput(const std::filesystem::path& path,
            std::string_view kind) {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            if (!output) {
                throw std::runtime_error("Failed to open " + std::string(kind) +
                    " output: " + path.generic_string());
            }
            return output;
        }

#if defined(_WIN32)
        using Microsoft::WRL::ComPtr;

        [[nodiscard]] std::string hresultText(HRESULT hr) {
            char text[16]{};
            std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(hr));
            return text;
        }

        void checkHr(HRESULT hr, const char* what) {
            if (FAILED(hr)) {
                throw std::runtime_error(std::string("JPEG XR: ") + what +
                    " failed (HRESULT " + hresultText(hr) + ").");
            }
        }

        // COM on the calling thread for the scope: initialized here if the
        // thread had no apartment (and uninitialized again), used as is if it
        // already had one of either model.
        class ComApartmentScope {
        public:
            ComApartmentScope() {
                const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (hr == RPC_E_CHANGED_MODE) return;
                checkHr(hr, "CoInitializeEx");
                initialized_ = true;
            }
            ~ComApartmentScope() {
                if (initialized_) CoUninitialize();
            }
            ComApartmentScope(const ComApartmentScope&) = delete;
            ComApartmentScope& operator=(const ComApartmentScope&) = delete;

        private:
            bool initialized_ = false;
        };

        [[nodiscard]] ComPtr<IWICImagingFactory> createWicFactory() {
            ComPtr<IWICImagingFactory> factory;
            checkHr(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
                "CoCreateInstance(WICImagingFactory)");
            return factory;
        }
#endif

    } // namespace

    std::string_view captureImageFormatName(CaptureImageFormat format) noexcept {
        switch (format) {
        case CaptureImageFormat::Pfm: return "pfm";
        case CaptureImageFormat::JpegXrScRgb: return "jxr";
        case CaptureImageFormat::PngPq: return "png-pq";
        }
        return "unknown";
    }

    std::string_view captureImageFormatExtension(CaptureImageFormat format) noexcept {
        switch (format) {
        case CaptureImageFormat::Pfm: return ".pfm";
        case CaptureImageFormat::JpegXrScRgb: return ".jxr";
        case CaptureImageFormat::PngPq: return ".png";
        }
        return "";
    }

    std::optional<CaptureImageFormat> parseCaptureImageFormat(std::string_view name) noexcept {
        for (const CaptureImageFormat format : { CaptureImageFormat::Pfm,
                 CaptureImageFormat::JpegXrScRgb, CaptureImageFormat::PngPq }) {
            if (captureImageFormatName(format) == name) return format;
        }
        return std::nullopt;
    }

    std::string_view hdrPrimariesName(HdrPrimaries primaries) noexcept {
        return primaries == HdrPrimaries::Rec709 ? "rec709" : "rec2020";
    }

    HdrOutputEncoding hdrOutputEncodingFromMetadata(const CaptureArtifactMetadata& metadata) {
        // Each field names the transport on its own; they must agree.
        std::optional<HdrPrimaries> fromProfile;
        const std::string& profile = metadata.displayProfile;
        if (profile.find("scrgb") != std::string::npos)
            fromProfile = HdrPrimaries::Rec709;
        else if (profile.find("hdr10") != std::string::npos ||
            profile.find("rec2100") != std::string::npos ||
            profile.find("rec2020") != std::string::npos)
            fromProfile = HdrPrimaries::Rec2020;
        std::optional<HdrPrimaries> fromTransfer;
        if (metadata.outputTransfer == "linear")
            fromTransfer = HdrPrimaries::Rec709;
        else if (metadata.outputTransfer == "st2084_pq")
            fromTransfer = HdrPrimaries::Rec2020;
        if (!fromProfile || !fromTransfer || *fromProfile != *fromTransfer) {
            throw std::invalid_argument("Capture metadata does not name an HDR output "
                "transport (display profile '" + profile + "', transfer '" +
                metadata.outputTransfer + "').");
        }
        const HdrOutputEncoding encoding{
            .primaries = *fromProfile,
            .paperWhiteNits = metadata.paperWhiteNits,
            .peakNits = metadata.peakNits,
        };
        requireEncoding(encoding);
        return encoding;
    }

    std::array<double, 3> convertHdrPrimaries(const std::array<double, 3>& rgb,
        HdrPrimaries from, HdrPrimaries to) noexcept {
        if (from == to) return rgb;
        return multiply(from == HdrPrimaries::Rec2020 ? Rec2020ToRec709 : Rec709ToRec2020, rgb);
    }

    std::array<double, 3> displayLinearToAbsoluteNits(
        const std::array<double, 3>& paperWhiteRelative,
        const HdrOutputEncoding& encoding, HdrPrimaries target) noexcept {
        const std::array<double, 3> nits{
            paperWhiteRelative[0] * encoding.paperWhiteNits,
            paperWhiteRelative[1] * encoding.paperWhiteNits,
            paperWhiteRelative[2] * encoding.paperWhiteNits,
        };
        return convertHdrPrimaries(nits, encoding.primaries, target);
    }

    std::vector<float> captureToAbsoluteNits(const FrameCapture& capture,
        const HdrOutputEncoding& encoding, HdrPrimaries target) {
        requireDisplayLinearHdr(capture);
        requireEncoding(encoding);
        std::vector<float> rgb;
        rgb.reserve(size_t(capture.width) * capture.height * 3u);
        uint64_t nonfinite = 0;
        for (uint32_t y = 0; y < capture.height; ++y) {
            for (uint32_t x = 0; x < capture.width; ++x) {
                const std::array<double, 3> nits = displayLinearToAbsoluteNits(
                    capturePixel(capture, x, y, nonfinite), encoding, target);
                for (const double value : nits) rgb.push_back(float(value));
            }
        }
        return rgb;
    }

    uint16_t pngPqCodeFromNits(double nits) noexcept {
        if (std::isnan(nits)) return 0;
        return uint16_t(std::lround(encodeSt2084(nits) * 65535.0));
    }

    uint16_t floatToHalfBits(float value) noexcept {
        const uint32_t bits = std::bit_cast<uint32_t>(value);
        const uint16_t sign = uint16_t((bits >> 16u) & 0x8000u);
        const uint32_t magnitude = bits & 0x7fffffffu;
        if (magnitude > 0x7f800000u) return uint16_t(sign | 0x7e00u);   // NaN
        if (magnitude >= 0x47800000u) return uint16_t(sign | 0x7c00u);  // >= 2^16: inf
        if (magnitude < 0x38800000u) {
            // Below the smallest normal half (2^-14): subnormal or zero.
            if (magnitude < 0x33000000u) return sign;  // < 2^-25 rounds to 0
            const uint32_t exponent = magnitude >> 23u;
            const uint32_t mantissa = (magnitude & 0x7fffffu) | 0x800000u;
            const uint32_t shift = 126u - exponent;
            uint32_t half = mantissa >> shift;
            const uint32_t remainder = mantissa & ((1u << shift) - 1u);
            const uint32_t midpoint = 1u << (shift - 1u);
            if (remainder > midpoint || (remainder == midpoint && (half & 1u))) ++half;
            return uint16_t(sign | half);
        }
        uint32_t half = ((magnitude >> 23u) - 112u) << 10u | ((magnitude >> 13u) & 0x3ffu);
        const uint32_t remainder = magnitude & 0x1fffu;
        // A carry into the exponent is the correct rounding (up to infinity).
        if (remainder > 0x1000u || (remainder == 0x1000u && (half & 1u))) ++half;
        return uint16_t(sign | half);
    }

    float halfBitsToFloat(uint16_t bits) noexcept {
        const uint32_t sign = uint32_t(bits & 0x8000u) << 16u;
        const uint32_t exponent = (bits >> 10u) & 0x1fu;
        const uint32_t mantissa = bits & 0x3ffu;
        if (exponent == 0) {
            const float magnitude = std::ldexp(float(mantissa), -24);
            return sign ? -magnitude : magnitude;
        }
        if (exponent == 0x1f)
            return std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13u));
        return std::bit_cast<float>(sign | ((exponent + 112u) << 23u) | (mantissa << 13u));
    }

    bool jpegXrSupported() noexcept {
#if defined(_WIN32)
        return true;
#else
        return false;
#endif
    }

    HdrImageSummary writeFrameCapturePngPq(const std::filesystem::path& path,
        const FrameCapture& capture, const HdrOutputEncoding& encoding) {
        requireDisplayLinearHdr(capture);
        requireEncoding(encoding);
        const size_t rowBytes = 1u + size_t(capture.width) * 6u;
        StoredZlibWriter zlib(rowBytes * capture.height);
        HdrImageSummary summary{ .primaries = HdrPrimaries::Rec2020 };
        double frameSum = 0.0;
        std::vector<uint8_t> row(rowBytes);
        for (uint32_t y = 0; y < capture.height; ++y) {
            row[0] = 0; // filter type None
            for (uint32_t x = 0; x < capture.width; ++x) {
                std::array<double, 3> nits = displayLinearToAbsoluteNits(
                    capturePixel(capture, x, y, summary.nonfiniteSamples),
                    encoding, HdrPrimaries::Rec2020);
                double pixelMaximum = 0.0;
                for (size_t channel = 0; channel < 3; ++channel) {
                    const double clamped = std::clamp(nits[channel], 0.0, 10000.0);
                    summary.clampedSamples += clamped != nits[channel];
                    nits[channel] = clamped;
                    pixelMaximum = std::max(pixelMaximum, clamped);
                    const uint16_t code = pngPqCodeFromNits(clamped);
                    row[1u + size_t(x) * 6u + channel * 2u] = uint8_t(code >> 8u);
                    row[2u + size_t(x) * 6u + channel * 2u] = uint8_t(code);
                }
                summary.maxCllNits = std::max(summary.maxCllNits, pixelMaximum);
                frameSum += pixelMaximum;
            }
            zlib.append(row.data(), row.size());
        }
        summary.maxFallNits = frameSum / (double(capture.width) * capture.height);
        const std::vector<uint8_t> idat = zlib.finish();

        std::ofstream output = openBinaryOutput(path, "PNG");
        constexpr uint8_t Signature[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
        output.write(reinterpret_cast<const char*>(Signature), sizeof(Signature));

        std::vector<uint8_t> ihdr;
        appendBigEndian32(ihdr, capture.width);
        appendBigEndian32(ihdr, capture.height);
        ihdr.push_back(16); // bit depth
        ihdr.push_back(2);  // colour type: truecolour (RGB)
        ihdr.push_back(0);  // compression: deflate
        ihdr.push_back(0);  // filter method 0
        ihdr.push_back(0);  // no interlace
        writeChunk(output, "IHDR", ihdr.data(), ihdr.size());

        // BT.2020 primaries (9), SMPTE ST 2084 (16), RGB (0), full range (1).
        constexpr uint8_t Cicp[4] = { 9, 16, 0, 1 };
        writeChunk(output, "cICP", Cicp, sizeof(Cicp));

        // Mastering display: the ACES 2 output's P3-D65 limiting primaries,
        // red, green, blue then the white point, in 0.00002 units; maximum
        // and minimum luminance in 0.0001 cd/m2.
        std::vector<uint8_t> mdcv;
        for (const double value : { 0.680, 0.320, 0.265, 0.690, 0.150, 0.060,
                 0.3127, 0.3290 })
            appendBigEndian16(mdcv, chromaticity(value));
        appendBigEndian32(mdcv, luminanceCode(encoding.peakNits));
        appendBigEndian32(mdcv, 0u);
        writeChunk(output, "mDCV", mdcv.data(), mdcv.size());

        std::vector<uint8_t> clli;
        appendBigEndian32(clli, luminanceCode(summary.maxCllNits));
        appendBigEndian32(clli, luminanceCode(summary.maxFallNits));
        writeChunk(output, "cLLI", clli.data(), clli.size());

        constexpr size_t IdatChunkBytes = size_t(1) << 20u;
        for (size_t offset = 0; offset < idat.size(); offset += IdatChunkBytes) {
            writeChunk(output, "IDAT", idat.data() + offset,
                std::min(IdatChunkBytes, idat.size() - offset));
        }
        writeChunk(output, "IEND", nullptr, 0);
        output.flush();
        if (!output) {
            throw std::runtime_error("Failed while writing PNG output: " +
                path.generic_string());
        }
        return summary;
    }

    void writeFrameCaptureSrgbPng(const std::filesystem::path& path,
        const FrameCapture& capture) {
        const bool rgba = capture.pixelFormat == FrameCapturePixelFormat::Rgba8Srgb;
        if ((!rgba && capture.pixelFormat != FrameCapturePixelFormat::Bgra8Srgb) ||
            capture.colorDomain != FrameCaptureColorDomain::DisplayEncodedSdr) {
            throw std::invalid_argument(
                "sRGB PNG output requires a display-encoded SDR 8-bit sRGB capture.");
        }
        if (capture.width == 0 || capture.height == 0 ||
            capture.width > 0x7fffffffu || capture.height > 0x7fffffffu) {
            throw std::invalid_argument("PNG image dimensions are invalid.");
        }
        if (capture.rowPitchBytes < uint64_t(capture.width) * 4u ||
            capture.pixels.size() < uint64_t(capture.rowPitchBytes) * capture.height) {
            throw std::invalid_argument("SDR capture pixel storage is truncated.");
        }
        const size_t rowBytes = 1u + size_t(capture.width) * 3u;
        StoredZlibWriter zlib(rowBytes * capture.height);
        std::vector<uint8_t> row(rowBytes);
        const size_t red = rgba ? 0u : 2u;
        const size_t blue = rgba ? 2u : 0u;
        for (uint32_t y = 0; y < capture.height; ++y) {
            row[0] = 0; // filter type None
            const auto* source = reinterpret_cast<const uint8_t*>(
                capture.pixels.data() + size_t(y) * capture.rowPitchBytes);
            for (uint32_t x = 0; x < capture.width; ++x) {
                row[1u + size_t(x) * 3u] = source[size_t(x) * 4u + red];
                row[2u + size_t(x) * 3u] = source[size_t(x) * 4u + 1u];
                row[3u + size_t(x) * 3u] = source[size_t(x) * 4u + blue];
            }
            zlib.append(row.data(), row.size());
        }
        const std::vector<uint8_t> idat = zlib.finish();

        std::ofstream output = openBinaryOutput(path, "PNG");
        constexpr uint8_t Signature[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
        output.write(reinterpret_cast<const char*>(Signature), sizeof(Signature));
        std::vector<uint8_t> ihdr;
        appendBigEndian32(ihdr, capture.width);
        appendBigEndian32(ihdr, capture.height);
        ihdr.push_back(8);  // bit depth
        ihdr.push_back(2);  // colour type: truecolour (RGB)
        ihdr.push_back(0);  // compression: deflate
        ihdr.push_back(0);  // filter method 0
        ihdr.push_back(0);  // no interlace
        writeChunk(output, "IHDR", ihdr.data(), ihdr.size());
        // sRGB, perceptual rendering intent (the values are already sRGB
        // encoded; viewers that honour colour management show them as is).
        constexpr uint8_t Srgb[1] = { 0 };
        writeChunk(output, "sRGB", Srgb, sizeof(Srgb));
        constexpr size_t IdatChunkBytes = size_t(1) << 20u;
        for (size_t offset = 0; offset < idat.size(); offset += IdatChunkBytes) {
            writeChunk(output, "IDAT", idat.data() + offset,
                std::min(IdatChunkBytes, idat.size() - offset));
        }
        writeChunk(output, "IEND", nullptr, 0);
        output.flush();
        if (!output) {
            throw std::runtime_error("Failed while writing PNG output: " +
                path.generic_string());
        }
    }

#if defined(_WIN32)

    HdrImageSummary writeFrameCaptureJpegXr(const std::filesystem::path& path,
        const FrameCapture& capture, const HdrOutputEncoding& encoding) {
        requireDisplayLinearHdr(capture);
        requireEncoding(encoding);
        HdrImageSummary summary{ .primaries = HdrPrimaries::Rec709 };
        const size_t stride = size_t(capture.width) * 4u * sizeof(uint16_t);
        std::vector<uint16_t> pixels(size_t(capture.width) * capture.height * 4u);
        double frameSum = 0.0;
        constexpr uint16_t HalfOne = 0x3c00u;
        for (uint32_t y = 0; y < capture.height; ++y) {
            for (uint32_t x = 0; x < capture.width; ++x) {
                const std::array<double, 3> nits = displayLinearToAbsoluteNits(
                    capturePixel(capture, x, y, summary.nonfiniteSamples),
                    encoding, HdrPrimaries::Rec709);
                uint16_t* out = pixels.data() + (size_t(y) * capture.width + x) * 4u;
                double pixelMaximum = 0.0;
                for (size_t channel = 0; channel < 3; ++channel) {
                    out[channel] = floatToHalfBits(float(nits[channel] / ScRgbNitsPerUnit));
                    pixelMaximum = std::max(pixelMaximum, nits[channel]);
                }
                out[3] = HalfOne;
                summary.maxCllNits = std::max(summary.maxCllNits, pixelMaximum);
                frameSum += pixelMaximum;
            }
        }
        summary.maxFallNits = frameSum / (double(capture.width) * capture.height);

        const ComApartmentScope apartment;
        {
            const ComPtr<IWICImagingFactory> factory = createWicFactory();
            ComPtr<IWICStream> stream;
            checkHr(factory->CreateStream(&stream), "CreateStream");
            checkHr(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE),
                "InitializeFromFilename");
            ComPtr<IWICBitmapEncoder> encoder;
            checkHr(factory->CreateEncoder(GUID_ContainerFormatWmp, nullptr, &encoder),
                "CreateEncoder(WMP)");
            checkHr(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache),
                "IWICBitmapEncoder::Initialize");
            ComPtr<IWICBitmapFrameEncode> frame;
            ComPtr<IPropertyBag2> options;
            checkHr(encoder->CreateNewFrame(&frame, &options), "CreateNewFrame");
            PROPBAG2 option{};
            option.pstrName = const_cast<LPOLESTR>(L"Lossless");
            VARIANT value{};
            value.vt = VT_BOOL;
            value.boolVal = VARIANT_TRUE;
            checkHr(options->Write(1, &option, &value), "encoder option Lossless");
            checkHr(frame->Initialize(options.Get()), "IWICBitmapFrameEncode::Initialize");
            checkHr(frame->SetSize(capture.width, capture.height), "SetSize");
            WICPixelFormatGUID format = GUID_WICPixelFormat64bppRGBAHalf;
            checkHr(frame->SetPixelFormat(&format), "SetPixelFormat");
            if (format != GUID_WICPixelFormat64bppRGBAHalf) {
                throw std::runtime_error(
                    "JPEG XR: the encoder does not accept 64bppRGBAHalf.");
            }
            const size_t bytes = pixels.size() * sizeof(uint16_t);
            if (stride > std::numeric_limits<UINT>::max() ||
                bytes > std::numeric_limits<UINT>::max()) {
                throw std::runtime_error("JPEG XR: image is too large for one write.");
            }
            checkHr(frame->WritePixels(capture.height, UINT(stride), UINT(bytes),
                reinterpret_cast<BYTE*>(pixels.data())), "WritePixels");
            checkHr(frame->Commit(), "IWICBitmapFrameEncode::Commit");
            checkHr(encoder->Commit(), "IWICBitmapEncoder::Commit");
            checkHr(stream->Commit(STGC_DEFAULT), "IWICStream::Commit");
        }
        return summary;
    }

    JpegXrHalfImage readJpegXrHalf(const std::filesystem::path& path) {
        const ComApartmentScope apartment;
        JpegXrHalfImage image{};
        {
            const ComPtr<IWICImagingFactory> factory = createWicFactory();
            ComPtr<IWICBitmapDecoder> decoder;
            checkHr(factory->CreateDecoderFromFilename(path.c_str(), nullptr,
                GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder),
                "CreateDecoderFromFilename");
            GUID container{};
            checkHr(decoder->GetContainerFormat(&container), "GetContainerFormat");
            if (container != GUID_ContainerFormatWmp)
                throw std::runtime_error("JPEG XR: the file is not a JPEG XR container.");
            ComPtr<IWICBitmapFrameDecode> frame;
            checkHr(decoder->GetFrame(0, &frame), "GetFrame");
            UINT width = 0, height = 0;
            checkHr(frame->GetSize(&width, &height), "GetSize");
            WICPixelFormatGUID format{};
            checkHr(frame->GetPixelFormat(&format), "GetPixelFormat");
            image.width = width;
            image.height = height;
            image.sourcePixelFormatHalfRgba = format == GUID_WICPixelFormat64bppRGBAHalf;
            ComPtr<IWICBitmapSource> source = frame;
            if (!image.sourcePixelFormatHalfRgba) {
                ComPtr<IWICFormatConverter> converter;
                checkHr(factory->CreateFormatConverter(&converter), "CreateFormatConverter");
                checkHr(converter->Initialize(frame.Get(), GUID_WICPixelFormat64bppRGBAHalf,
                    WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom),
                    "IWICFormatConverter::Initialize");
                source = converter;
            }
            image.rgbaHalf.resize(size_t(width) * height * 4u);
            const size_t stride = size_t(width) * 4u * sizeof(uint16_t);
            checkHr(source->CopyPixels(nullptr, UINT(stride),
                UINT(image.rgbaHalf.size() * sizeof(uint16_t)),
                reinterpret_cast<BYTE*>(image.rgbaHalf.data())), "CopyPixels");
        }
        return image;
    }

#else

    HdrImageSummary writeFrameCaptureJpegXr(const std::filesystem::path&,
        const FrameCapture&, const HdrOutputEncoding&) {
        throw std::runtime_error("JPEG XR output is unsupported on this platform.");
    }

    JpegXrHalfImage readJpegXrHalf(const std::filesystem::path&) {
        throw std::runtime_error("JPEG XR input is unsupported on this platform.");
    }

#endif

} // namespace Iridium
