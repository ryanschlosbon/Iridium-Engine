// M9c C2 (D-C2b): HDR screenshot writers. The PNG is checked by an
// independent chunk/zlib parser written here and by stb_image's 16-bit
// decoder; the JPEG XR file is decoded back through WIC.
#include "capture/CaptureArtifact.h"
#include "capture/HdrImageWriters.h"
#include "renderer/color/SceneColor.h"
#include "utils/Sha256.h"

#include <nlohmann/json.hpp>
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

    using namespace Iridium;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    std::filesystem::path testRoot() {
        return std::filesystem::current_path() / "hdr_image_writers_test_output";
    }

    std::vector<uint8_t> readBytes(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    }

    using Rgb = std::array<double, 3>;

    // A display-linear HDR capture of `relative` (paper-white-relative RGB,
    // top-left order), with row padding to exercise the pitch.
    FrameCapture makeHdrCapture(uint32_t width, uint32_t height,
        const std::vector<Rgb>& relative) {
        FrameCapture capture{};
        capture.captureId = 3;
        capture.width = width;
        capture.height = height;
        capture.rowPitchBytes = width * 4u * sizeof(float) + 16u;
        capture.pixelFormat = FrameCapturePixelFormat::Rgba32Float;
        capture.colorDomain = FrameCaptureColorDomain::DisplayLinearHdr;
        capture.pixels.assign(size_t(capture.rowPitchBytes) * height, std::byte{ 0xcd });
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const Rgb& value = relative[size_t(y) * width + x];
                const float rgba[4] = { float(value[0]), float(value[1]), float(value[2]), 1.0f };
                std::memcpy(capture.pixels.data() + size_t(y) * capture.rowPitchBytes +
                    size_t(x) * sizeof(rgba), rgba, sizeof(rgba));
            }
        }
        return capture;
    }

    // Rec.2020 absolute nits of a test pattern: greys (including 100/203/1000
    // nits), saturated Rec.2020 colours (negative in Rec.709), very dark and
    // very bright values.
    std::vector<Rgb> rec2020Pattern(uint32_t width, uint32_t height) {
        std::vector<Rgb> nits;
        nits.reserve(size_t(width) * height);
        const std::array<Rgb, 9> fixed{ {
            { 100.0, 100.0, 100.0 }, { 203.0, 203.0, 203.0 }, { 1000.0, 1000.0, 1000.0 },
            { 600.0, 0.0, 0.0 }, { 0.0, 800.0, 0.0 }, { 0.0, 0.0, 300.0 },
            { 0.0, 0.0, 0.0 }, { 0.005, 0.01, 0.02 }, { 4000.0, 2000.0, 9000.0 },
        } };
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const size_t index = size_t(y) * width + x;
                if (index < fixed.size()) {
                    nits.push_back(fixed[index]);
                    continue;
                }
                const double u = (x + 0.5) / width, v = (y + 0.5) / height;
                nits.push_back({ 1000.0 * u * u, 500.0 * v, 50.0 * (1.0 - u) + 3.0 * v });
            }
        }
        return nits;
    }

    struct TransportCaptures {
        FrameCapture scRgb;
        HdrOutputEncoding scRgbEncoding;
        FrameCapture hdr10;
        HdrOutputEncoding hdr10Encoding;
        std::vector<Rgb> rec2020Nits;
    };

    // The same absolute image as each transport's output target holds it:
    // HDR10 linear Rec.2020 / paper white; scRGB the renderer's Rec.709
    // conversion / paper white.
    TransportCaptures makeTransportCaptures(uint32_t width, uint32_t height) {
        constexpr double paperWhite = 203.0;
        constexpr double peak = 10000.0;
        TransportCaptures result{};
        result.rec2020Nits = rec2020Pattern(width, height);
        std::vector<Rgb> hdr10, scRgb;
        for (const Rgb& nits : result.rec2020Nits) {
            hdr10.push_back({ nits[0] / paperWhite, nits[1] / paperWhite, nits[2] / paperWhite });
            const Color::Rgb rec709 = Color::linearRec2020ToLinearSrgb({ nits[0], nits[1], nits[2] });
            scRgb.push_back({ rec709.r / paperWhite, rec709.g / paperWhite, rec709.b / paperWhite });
        }
        result.hdr10 = makeHdrCapture(width, height, hdr10);
        result.scRgb = makeHdrCapture(width, height, scRgb);
        result.hdr10Encoding = { HdrPrimaries::Rec2020, paperWhite, peak };
        result.scRgbEncoding = { HdrPrimaries::Rec709, paperWhite, peak };
        return result;
    }

    // --- independent PNG parsing ------------------------------------------------

    uint32_t bitwiseCrc32(const uint8_t* data, size_t size, uint32_t crc = 0xffffffffu) {
        for (size_t index = 0; index < size; ++index) {
            crc ^= data[index];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1u) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
        return crc;
    }

    uint32_t simpleAdler32(const std::vector<uint8_t>& data) {
        uint32_t a = 1, b = 0;
        for (const uint8_t byte : data) {
            a = (a + byte) % 65521u;
            b = (b + a) % 65521u;
        }
        return (b << 16u) | a;
    }

    uint32_t be32(const uint8_t* p) {
        return (uint32_t(p[0]) << 24u) | (uint32_t(p[1]) << 16u) | (uint32_t(p[2]) << 8u) | p[3];
    }
    uint16_t be16(const uint8_t* p) { return uint16_t((p[0] << 8u) | p[1]); }

    struct PngChunk {
        std::string type;
        std::vector<uint8_t> data;
    };

    struct ParsedPng {
        std::vector<PngChunk> chunks;
        std::vector<uint8_t> zlib;
        std::vector<uint8_t> raw;
        size_t storedBlocks = 0;
        bool ok = false;
        std::string error;
    };

    ParsedPng parsePng(const std::vector<uint8_t>& file) {
        ParsedPng png{};
        constexpr uint8_t signature[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
        if (file.size() < 8 || std::memcmp(file.data(), signature, 8) != 0) {
            png.error = "signature";
            return png;
        }
        size_t offset = 8;
        while (offset < file.size()) {
            if (file.size() - offset < 12) { png.error = "truncated chunk"; return png; }
            const uint32_t length = be32(&file[offset]);
            if (file.size() - offset - 12 < length) { png.error = "chunk length"; return png; }
            PngChunk chunk{ std::string(reinterpret_cast<const char*>(&file[offset + 4]), 4),
                std::vector<uint8_t>(file.begin() + offset + 8, file.begin() + offset + 8 + length) };
            const uint32_t crc = bitwiseCrc32(&file[offset + 4], 4u + length) ^ 0xffffffffu;
            if (crc != be32(&file[offset + 8 + length])) { png.error = "crc " + chunk.type; return png; }
            if (chunk.type == "IDAT")
                png.zlib.insert(png.zlib.end(), chunk.data.begin(), chunk.data.end());
            png.chunks.push_back(std::move(chunk));
            offset += 12u + length;
        }
        // zlib: header, stored blocks, Adler-32.
        const std::vector<uint8_t>& z = png.zlib;
        if (z.size() < 6 || z[0] != 0x78 || ((z[0] << 8u) | z[1]) % 31u != 0 || (z[1] & 0x20u)) {
            png.error = "zlib header";
            return png;
        }
        size_t at = 2;
        bool final = false;
        while (!final) {
            if (z.size() - at < 5) { png.error = "block header"; return png; }
            const uint8_t header = z[at];
            final = (header & 1u) != 0;
            if ((header >> 1u) != 0) { png.error = "not a stored block"; return png; }
            const uint16_t len = uint16_t(z[at + 1] | (z[at + 2] << 8u));
            const uint16_t nlen = uint16_t(z[at + 3] | (z[at + 4] << 8u));
            if (uint16_t(~len) != nlen) { png.error = "NLEN"; return png; }
            at += 5;
            if (z.size() - at < len) { png.error = "block data"; return png; }
            png.raw.insert(png.raw.end(), z.begin() + at, z.begin() + at + len);
            at += len;
            ++png.storedBlocks;
        }
        if (z.size() - at != 4) { png.error = "adler position"; return png; }
        if (be32(&z[at]) != simpleAdler32(png.raw)) { png.error = "adler32"; return png; }
        png.ok = true;
        return png;
    }

    uint16_t sceneColorPqCode(double nits) {
        return uint16_t(std::lround(Color::encodeSt2084FromNits(
            std::clamp(nits, 0.0, 10000.0)) * 65535.0));
    }

    // --- tests ----------------------------------------------------------------------

    bool testHalfConversion() {
        for (uint32_t bits = 0; bits <= 0xffffu; ++bits) {
            const uint16_t half = uint16_t(bits);
            const bool nan = (half & 0x7c00u) == 0x7c00u && (half & 0x3ffu) != 0;
            const float value = halfBitsToFloat(half);
            const float reference = Color::halfToFloat(half);
            if (nan) {
                CHECK(std::isnan(value) && std::isnan(reference));
                CHECK(std::isnan(halfBitsToFloat(floatToHalfBits(value))));
                continue;
            }
            CHECK(std::memcmp(&value, &reference, sizeof(float)) == 0);
            CHECK(floatToHalfBits(value) == half);
        }
        // Ties round to even; overflow goes to infinity.
        CHECK(floatToHalfBits(1.0f + std::ldexp(1.0f, -11)) == 0x3c00u);
        CHECK(floatToHalfBits(1.0f + 3.0f * std::ldexp(1.0f, -11)) == 0x3c02u);
        CHECK(floatToHalfBits(65519.0f) == 0x7bffu);
        CHECK(floatToHalfBits(65520.0f) == 0x7c00u);
        CHECK(floatToHalfBits(-1.0e6f) == 0xfc00u);
        CHECK(floatToHalfBits(std::ldexp(1.0f, -25)) == 0x0000u);
        CHECK(floatToHalfBits(std::ldexp(1.5f, -25)) == 0x0001u);
        CHECK(floatToHalfBits(-0.0f) == 0x8000u);
        return true;
    }

    bool testEncodingFromMetadata() {
        CaptureArtifactMetadata metadata{};
        metadata.displayProfile = "windows_scrgb_extended_srgb_linear";
        metadata.outputTransfer = "linear";
        metadata.paperWhiteNits = 203.0;
        metadata.peakNits = 1000.0;
        HdrOutputEncoding encoding = hdrOutputEncodingFromMetadata(metadata);
        CHECK(encoding.primaries == HdrPrimaries::Rec709);
        CHECK(encoding.paperWhiteNits == 203.0 && encoding.peakNits == 1000.0);
        metadata.displayProfile = "windows_hdr10_rec2100_pq";
        metadata.outputTransfer = "st2084_pq";
        encoding = hdrOutputEncodingFromMetadata(metadata);
        CHECK(encoding.primaries == HdrPrimaries::Rec2020);
        for (const auto& [profile, transfer] : {
                 std::pair{ "windows_sdr_rec709_srgb", "iec_61966_2_1_srgb" },
                 std::pair{ "windows_hdr10_rec2100_pq", "linear" },
                 std::pair{ "", "" } }) {
            metadata.displayProfile = profile;
            metadata.outputTransfer = transfer;
            bool rejected = false;
            try { (void)hdrOutputEncodingFromMetadata(metadata); }
            catch (const std::invalid_argument&) { rejected = true; }
            CHECK(rejected);
        }
        metadata.displayProfile = "windows_hdr10_rec2100_pq";
        metadata.outputTransfer = "st2084_pq";
        metadata.paperWhiteNits = 0.0;
        bool rejected = false;
        try { (void)hdrOutputEncodingFromMetadata(metadata); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
        return true;
    }

    bool testTransportConversionAgreement() {
        const TransportCaptures captures = makeTransportCaptures(23, 7);
        for (const HdrPrimaries target : { HdrPrimaries::Rec709, HdrPrimaries::Rec2020 }) {
            const std::vector<float> fromScRgb =
                captureToAbsoluteNits(captures.scRgb, captures.scRgbEncoding, target);
            const std::vector<float> fromHdr10 =
                captureToAbsoluteNits(captures.hdr10, captures.hdr10Encoding, target);
            CHECK(fromScRgb.size() == fromHdr10.size());
            // Float storage of the capture: relative to the pixel's largest
            // component (the primaries conversion mixes channels).
            for (size_t pixel = 0; pixel < fromScRgb.size() / 3; ++pixel) {
                double magnitude = 1.0;
                for (size_t channel = 0; channel < 3; ++channel)
                    magnitude = std::max(magnitude, std::abs(double(fromHdr10[pixel * 3 + channel])));
                for (size_t channel = 0; channel < 3; ++channel) {
                    const size_t index = pixel * 3 + channel;
                    CHECK(std::abs(double(fromScRgb[index]) - fromHdr10[index]) <= 1.0e-5 * magnitude);
                }
            }
            if (target == HdrPrimaries::Rec2020) {
                for (size_t pixel = 0; pixel < captures.rec2020Nits.size(); ++pixel) {
                    for (size_t channel = 0; channel < 3; ++channel) {
                        const double expected = captures.rec2020Nits[pixel][channel];
                        CHECK(std::abs(fromHdr10[pixel * 3 + channel] - expected) <=
                            1.0e-6 * std::max(1.0, expected));
                    }
                }
            }
        }
        // Saturated Rec.2020 red is negative in Rec.709.
        const std::vector<float> rec709 = captureToAbsoluteNits(
            captures.hdr10, captures.hdr10Encoding, HdrPrimaries::Rec709);
        CHECK(rec709[3 * 3 + 1] < 0.0f);

        // The files agree too: PNG codes within 1, JXR halves within 1 ulp.
        const std::filesystem::path root = testRoot() / "agreement";
        std::filesystem::create_directories(root);
        (void)writeFrameCapturePngPq(root / "scrgb.png", captures.scRgb, captures.scRgbEncoding);
        (void)writeFrameCapturePngPq(root / "hdr10.png", captures.hdr10, captures.hdr10Encoding);
        const ParsedPng a = parsePng(readBytes(root / "scrgb.png"));
        const ParsedPng b = parsePng(readBytes(root / "hdr10.png"));
        CHECK(a.ok && b.ok && a.raw.size() == b.raw.size());
        constexpr size_t rowBytes = 1u + 23u * 6u;
        for (size_t row = 0; row < 7; ++row) {
            for (size_t sample = 0; sample < 23u * 3u; ++sample) {
                const size_t at = row * rowBytes + 1u + sample * 2u;
                const int codeA = be16(&a.raw[at]), codeB = be16(&b.raw[at]);
                // Within one code, or (near black, where PQ is steepest) the
                // same nits to float precision of the pixel.
                const Rgb& reference = captures.rec2020Nits[row * 23u + sample / 3u];
                const double magnitude = std::max({ 1.0, reference[0], reference[1], reference[2] });
                const double nitsA = Color::decodeSt2084ToNits(codeA / 65535.0);
                const double nitsB = Color::decodeSt2084ToNits(codeB / 65535.0);
                CHECK(std::abs(codeA - codeB) <= 1 || std::abs(nitsA - nitsB) <= 1.0e-5 * magnitude);
            }
        }
        if (jpegXrSupported()) {
            (void)writeFrameCaptureJpegXr(root / "scrgb.jxr", captures.scRgb, captures.scRgbEncoding);
            (void)writeFrameCaptureJpegXr(root / "hdr10.jxr", captures.hdr10, captures.hdr10Encoding);
            const JpegXrHalfImage x = readJpegXrHalf(root / "scrgb.jxr");
            const JpegXrHalfImage y = readJpegXrHalf(root / "hdr10.jxr");
            CHECK(x.rgbaHalf.size() == y.rgbaHalf.size());
            for (size_t index = 0; index < x.rgbaHalf.size(); ++index) {
                const float fx = halfBitsToFloat(x.rgbaHalf[index]);
                const float fy = halfBitsToFloat(y.rgbaHalf[index]);
                // Within one half ulp of the larger magnitude (or tiny).
                const float ulp = std::ldexp(1.0f, std::max(-24,
                    int(std::floor(std::log2(std::max(std::abs(fx), 1.0e-8f)))) - 10));
                CHECK(std::abs(fx - fy) <= ulp);
            }
        }
        return true;
    }

    bool testPngStructureAndStbReadBack() {
        // 512x384: several stored blocks and more than one IDAT chunk.
        constexpr uint32_t width = 512, height = 384;
        const TransportCaptures captures = makeTransportCaptures(width, height);
        const std::filesystem::path root = testRoot() / "png";
        std::filesystem::create_directories(root);
        const std::filesystem::path path = root / "pattern.png";
        const HdrImageSummary summary =
            writeFrameCapturePngPq(path, captures.hdr10, captures.hdr10Encoding);
        const std::vector<uint8_t> file = readBytes(path);
        const ParsedPng png = parsePng(file);
        if (!png.ok) std::cerr << "  png error: " << png.error << '\n';
        CHECK(png.ok);
        CHECK(png.storedBlocks > 1);

        // Chunk order: IHDR, cICP, mDCV, cLLI, IDAT..., IEND.
        CHECK(png.chunks.size() >= 6);
        CHECK(png.chunks[0].type == "IHDR");
        CHECK(png.chunks[1].type == "cICP");
        CHECK(png.chunks[2].type == "mDCV");
        CHECK(png.chunks[3].type == "cLLI");
        size_t idatCount = 0;
        for (size_t index = 4; index + 1 < png.chunks.size(); ++index) {
            CHECK(png.chunks[index].type == "IDAT");
            ++idatCount;
        }
        CHECK(idatCount > 1);
        CHECK(png.chunks.back().type == "IEND" && png.chunks.back().data.empty());

        const std::vector<uint8_t>& ihdr = png.chunks[0].data;
        CHECK(ihdr.size() == 13);
        CHECK(be32(&ihdr[0]) == width && be32(&ihdr[4]) == height);
        CHECK(ihdr[8] == 16 && ihdr[9] == 2 && ihdr[10] == 0 && ihdr[11] == 0 && ihdr[12] == 0);
        CHECK((png.chunks[1].data == std::vector<uint8_t>{ 9, 16, 0, 1 }));

        const std::vector<uint8_t>& mdcv = png.chunks[2].data;
        CHECK(mdcv.size() == 24);
        constexpr uint16_t primaries[8] = { 34000, 16000, 13250, 34500, 7500, 3000, 15635, 16450 };
        for (size_t index = 0; index < 8; ++index) CHECK(be16(&mdcv[index * 2]) == primaries[index]);
        CHECK(be32(&mdcv[16]) == uint32_t(captures.hdr10Encoding.peakNits * 10000.0));
        CHECK(be32(&mdcv[20]) == 0u);

        // Rows: filter 0, then big-endian RGB16 PQ codes.
        CHECK(png.raw.size() == size_t(height) * (1u + width * 6u));
        double maxCll = 0.0, frameSum = 0.0;
        std::vector<uint16_t> parsedSamples;
        parsedSamples.reserve(size_t(width) * height * 3u);
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* row = &png.raw[size_t(y) * (1u + width * 6u)];
            CHECK(row[0] == 0);
            for (uint32_t x = 0; x < width; ++x) {
                const Rgb& nits = captures.rec2020Nits[size_t(y) * width + x];
                double pixelMaximum = 0.0;
                for (size_t channel = 0; channel < 3; ++channel) {
                    const uint16_t code = be16(row + 1 + x * 6u + channel * 2u);
                    parsedSamples.push_back(code);
                    CHECK(std::abs(int(code) - int(sceneColorPqCode(nits[channel]))) <= 1);
                    pixelMaximum = std::max(pixelMaximum, std::clamp(nits[channel], 0.0, 10000.0));
                }
                maxCll = std::max(maxCll, pixelMaximum);
                frameSum += pixelMaximum;
            }
        }
        const double maxFall = frameSum / (double(width) * height);
        const std::vector<uint8_t>& clli = png.chunks[3].data;
        CHECK(clli.size() == 8);
        // The writer sees float paper-white-relative samples: ~1e-7 relative.
        CHECK(std::abs(double(be32(&clli[0])) - maxCll * 10000.0) <= 1.0 + maxCll * 10000.0 * 1.0e-6);
        CHECK(std::abs(double(be32(&clli[4])) - maxFall * 10000.0) <= 1.0 + maxFall * 10000.0 * 1.0e-6);
        CHECK(std::abs(summary.maxCllNits - maxCll) <= 1.0e-6 * maxCll);
        CHECK(std::abs(summary.maxFallNits - maxFall) <= 1.0e-6 * maxFall);
        CHECK(summary.primaries == HdrPrimaries::Rec2020);
        CHECK(summary.nonfiniteSamples == 0);

        // The reference greys: 100, 203 and 1000 nits are pixels 0..2.
        for (size_t pixel = 0; pixel < 3; ++pixel) {
            const double nits = captures.rec2020Nits[pixel][0];
            const int code = parsedSamples[pixel * 3];
            CHECK(std::abs(code - int(sceneColorPqCode(nits))) <= 1);
            CHECK(std::abs(int(pngPqCodeFromNits(nits)) - int(sceneColorPqCode(nits))) <= 1);
        }

        // stb_image's 16-bit decoder sees exactly the same samples.
        int decodedWidth = 0, decodedHeight = 0, channels = 0;
        stbi_us* decoded = stbi_load_16_from_memory(file.data(), int(file.size()),
            &decodedWidth, &decodedHeight, &channels, 3);
        CHECK(decoded != nullptr);
        const bool sameSize = decodedWidth == int(width) && decodedHeight == int(height) &&
            channels == 3;
        const bool sameSamples = sameSize && std::equal(parsedSamples.begin(),
            parsedSamples.end(), decoded);
        stbi_image_free(decoded);
        CHECK(sameSize);
        CHECK(sameSamples);
        return true;
    }

    bool testPngClampsOutOfRange() {
        // Negative after conversion and above 10000 nits are clamped and
        // counted; nonfinite samples are zeroed and counted.
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const FrameCapture capture = makeHdrCapture(3, 1,
            { Rgb{ -1.0, 0.5, 0.25 }, Rgb{ 100.0, 0.0, 0.0 }, Rgb{ double(nan), 1.0, 1.0 } });
        const std::filesystem::path path = testRoot() / "clamp.png";
        std::filesystem::create_directories(path.parent_path());
        const HdrImageSummary summary = writeFrameCapturePngPq(path, capture,
            HdrOutputEncoding{ HdrPrimaries::Rec2020, 203.0, 1000.0 });
        CHECK(summary.clampedSamples == 2);
        CHECK(summary.nonfiniteSamples == 1);
        CHECK(summary.maxCllNits == 10000.0);
        const ParsedPng png = parsePng(readBytes(path));
        CHECK(png.ok);
        CHECK(be16(&png.raw[1]) == 0);           // -203 nits -> 0
        CHECK(be16(&png.raw[1 + 6]) == 65535);   // 20300 nits -> 10000
        CHECK(be16(&png.raw[1 + 12]) == 0);      // NaN -> 0
        return true;
    }

    bool testJpegXrRoundTrip() {
        if (!jpegXrSupported()) {
            std::cout << "  JPEG XR unsupported on this platform; skipped\n";
            return true;
        }
        // scRGB transport with paper white 80 nits: the file's scRGB values
        // are the capture values, so every half is known exactly.
        constexpr uint32_t width = 37, height = 23;
        std::vector<Rgb> values;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const double t = double(y * width + x) / double(width * height - 1);
                values.push_back({ -0.5 + 125.5 * t * t, 3.0 - 6.0 * t, 0.001 + 40.0 * t });
            }
        }
        values[0] = { -0.25, 1.5, 12.5 };
        const FrameCapture capture = makeHdrCapture(width, height, values);
        const HdrOutputEncoding encoding{ HdrPrimaries::Rec709, 80.0, 10000.0 };
        const std::filesystem::path root = testRoot() / "jxr";
        std::filesystem::create_directories(root);
        const HdrImageSummary summary =
            writeFrameCaptureJpegXr(root / "pattern.jxr", capture, encoding);
        CHECK(summary.primaries == HdrPrimaries::Rec709);
        const JpegXrHalfImage image = readJpegXrHalf(root / "pattern.jxr");
        CHECK(image.width == width && image.height == height);
        CHECK(image.sourcePixelFormatHalfRgba);
        CHECK(image.rgbaHalf.size() == size_t(width) * height * 4u);
        bool negative = false, aboveOne = false;
        for (size_t pixel = 0; pixel < values.size(); ++pixel) {
            for (size_t channel = 0; channel < 3; ++channel) {
                const uint16_t expected = floatToHalfBits(float(values[pixel][channel]));
                const uint16_t actual = image.rgbaHalf[pixel * 4 + channel];
                if (actual != expected) {
                    std::cerr << "  pixel " << pixel << " channel " << channel << ": 0x"
                        << std::hex << actual << " != 0x" << expected << std::dec << '\n';
                    return false;
                }
                negative |= halfBitsToFloat(actual) < 0.0f;
                aboveOne |= halfBitsToFloat(actual) > 1.0f;
            }
            CHECK(image.rgbaHalf[pixel * 4 + 3] == 0x3c00u);
        }
        CHECK(negative && aboveOne);
        CHECK(image.rgbaHalf[0] == floatToHalfBits(-0.25f));
        return true;
    }

    // M9c C3: the SDR screenshot PNG (8-bit RGB, sRGB chunk) from RGBA and
    // BGRA captures with row padding.
    bool testSrgbPng() {
        constexpr uint32_t width = 300, height = 80;   // two stored deflate blocks
        for (const bool bgra : { false, true }) {
            FrameCapture capture{};
            capture.width = width;
            capture.height = height;
            capture.rowPitchBytes = width * 4u + 12u;
            capture.pixelFormat = bgra ? FrameCapturePixelFormat::Bgra8Srgb
                : FrameCapturePixelFormat::Rgba8Srgb;
            capture.colorDomain = FrameCaptureColorDomain::DisplayEncodedSdr;
            capture.pixels.assign(size_t(capture.rowPitchBytes) * height, std::byte{ 0xcd });
            std::vector<uint8_t> expected;
            for (uint32_t y = 0; y < height; ++y) {
                for (uint32_t x = 0; x < width; ++x) {
                    const uint8_t r = uint8_t(x * 7u + y), g = uint8_t(x ^ (y * 31u)),
                        b = uint8_t(255u - x);
                    expected.insert(expected.end(), { r, g, b });
                    const uint8_t stored[4] = { bgra ? b : r, g, bgra ? r : b, 200 };
                    std::memcpy(capture.pixels.data() + size_t(y) * capture.rowPitchBytes +
                        size_t(x) * 4u, stored, 4);
                }
            }
            const std::filesystem::path path = testRoot() /
                (bgra ? "sdr-bgra.png" : "sdr-rgba.png");
            std::filesystem::create_directories(path.parent_path());
            writeFrameCaptureSrgbPng(path, capture);
            const std::vector<uint8_t> file = readBytes(path);
            const ParsedPng png = parsePng(file);
            if (!png.ok) std::cerr << "  " << png.error << '\n';
            CHECK(png.ok);
            CHECK(png.storedBlocks > 1);
            bool srgbChunk = false;
            for (const PngChunk& chunk : png.chunks)
                srgbChunk |= chunk.type == "sRGB" && chunk.data.size() == 1 &&
                    chunk.data[0] == 0;
            CHECK(srgbChunk);
            int decodedWidth = 0, decodedHeight = 0, channels = 0;
            stbi_uc* decoded = stbi_load_from_memory(file.data(), int(file.size()),
                &decodedWidth, &decodedHeight, &channels, 3);
            CHECK(decoded != nullptr);
            const bool same = decodedWidth == int(width) && decodedHeight == int(height) &&
                channels == 3 && std::equal(expected.begin(), expected.end(), decoded);
            stbi_image_free(decoded);
            CHECK(same);
        }
        // Not an SDR capture.
        bool rejected = false;
        try {
            writeFrameCaptureSrgbPng(testRoot() / "bad.png",
                makeHdrCapture(1, 1, { Rgb{ 1.0, 1.0, 1.0 } }));
        }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
        return true;
    }

    bool testDeterminism() {
        const TransportCaptures captures = makeTransportCaptures(97, 41);
        const std::filesystem::path root = testRoot() / "determinism";
        std::filesystem::create_directories(root);
        (void)writeFrameCapturePngPq(root / "a.png", captures.scRgb, captures.scRgbEncoding);
        (void)writeFrameCapturePngPq(root / "b.png", captures.scRgb, captures.scRgbEncoding);
        CHECK(readBytes(root / "a.png") == readBytes(root / "b.png"));
        if (jpegXrSupported()) {
            (void)writeFrameCaptureJpegXr(root / "a.jxr", captures.scRgb, captures.scRgbEncoding);
            (void)writeFrameCaptureJpegXr(root / "b.jxr", captures.scRgb, captures.scRgbEncoding);
            const std::vector<uint8_t> a = readBytes(root / "a.jxr");
            CHECK(!a.empty());
            CHECK(a == readBytes(root / "b.jxr"));
        }
        return true;
    }

    CaptureArtifactMetadata hdr10Metadata() {
        CaptureArtifactMetadata metadata{};
        metadata.fixtureId = "hdr_shot";
        metadata.cameraId = "front";
        metadata.displayProfile = "windows_hdr10_rec2100_pq";
        metadata.outputTransfer = "st2084_pq";
        metadata.paperWhiteNits = 203.0;
        metadata.peakNits = 1000.0;
        return metadata;
    }

    bool testCaptureArtifactAdditionalImages() {
        const std::filesystem::path root = testRoot() / "artifact";
        const TransportCaptures captures = makeTransportCaptures(16, 9);
        CaptureArtifactMetadata metadata = hdr10Metadata();

        // Default: PFM only, no additional_images key.
        const CaptureArtifactPaths plain =
            writeCaptureArtifact(root / "plain", captures.hdr10, metadata);
        CHECK(plain.additionalImages.empty());
        {
            std::ifstream input(plain.metadata);
            const nlohmann::json sidecar = nlohmann::json::parse(input);
            CHECK(!sidecar.contains("additional_images"));
        }

        // Duplicates and pfm are ignored; canonical order jxr, png-pq.
        metadata.additionalImageFormats = { CaptureImageFormat::PngPq, CaptureImageFormat::Pfm,
            CaptureImageFormat::JpegXrScRgb, CaptureImageFormat::PngPq };
        const CaptureArtifactPaths paths =
            writeCaptureArtifact(root / "hdr", captures.hdr10, metadata);
        CHECK(paths.imageSha256 == plain.imageSha256);
        CHECK(paths.image.extension() == ".pfm");
        const size_t expectedFiles = jpegXrSupported() ? 2u : 1u;
        CHECK(paths.additionalImages.size() == expectedFiles);
        std::ifstream input(paths.metadata);
        const nlohmann::json sidecar = nlohmann::json::parse(input);
        CHECK(sidecar.at("image").at("sha256") == plain.imageSha256);
        const nlohmann::json& additional = sidecar.at("additional_images");
        CHECK(additional.size() == 2);
        CHECK(additional[0].at("format") == "jxr");
        CHECK(additional[1].at("format") == "png-pq");
        for (const nlohmann::json& entry : additional) {
            const std::filesystem::path file = paths.image.parent_path() /
                entry.at("path").get<std::string>();
            CHECK(file.stem() == paths.image.stem());
            CHECK(std::filesystem::exists(file));
            CHECK(entry.at("sha256") == sha256File(file));
            CHECK(entry.at("conversion").at("source_primaries") == "rec2020");
            CHECK(entry.at("conversion").at("paper_white_nits") == 203.0);
            CHECK(entry.at("conversion").at("peak_nits") == 1000.0);
            CHECK(entry.at("max_cll_nits").get<double>() > 0.0);
            CHECK(entry.at("max_fall_nits").get<double>() > 0.0);
        }
        CHECK(additional[0].at("primaries") == "rec709");
        CHECK(additional[0].at("nits_per_unit") == 80.0);
        CHECK(additional[1].at("primaries") == "rec2020");
        CHECK(additional[1].at("transfer") == "st2084_pq");
        CHECK((additional[1].at("cicp") == nlohmann::json{ 9, 16, 0, 1 }));
        for (const auto& entry : std::filesystem::directory_iterator(root / "hdr"))
            CHECK(entry.path().extension() != ".tmp");

        // A non-HDR capture records the requested files as skipped.
        FrameCapture sdr{};
        sdr.width = 2;
        sdr.height = 1;
        sdr.rowPitchBytes = 8;
        sdr.pixelFormat = FrameCapturePixelFormat::Rgba8Srgb;
        sdr.colorDomain = FrameCaptureColorDomain::DisplayEncodedSdr;
        sdr.pixels.assign(8, std::byte{ 128 });
        CaptureArtifactMetadata sdrMetadata{};
        sdrMetadata.additionalImageFormats = { CaptureImageFormat::JpegXrScRgb };
        const CaptureArtifactPaths sdrPaths =
            writeCaptureArtifact(root / "sdr", sdr, sdrMetadata);
        CHECK(sdrPaths.additionalImages.empty());
        std::ifstream sdrInput(sdrPaths.metadata);
        const nlohmann::json sdrSidecar = nlohmann::json::parse(sdrInput);
        CHECK(sdrSidecar.at("additional_images").size() == 1);
        CHECK(sdrSidecar.at("additional_images")[0].contains("skipped"));
        CHECK(!sdrSidecar.at("additional_images")[0].contains("path"));

        // An HDR capture whose metadata names no HDR transport is an error,
        // and leaves nothing behind.
        CaptureArtifactMetadata unknown = hdr10Metadata();
        unknown.displayProfile = "windows_sdr_rec709_srgb";
        unknown.outputTransfer = "iec_61966_2_1_srgb";
        unknown.additionalImageFormats = { CaptureImageFormat::PngPq };
        bool rejected = false;
        try { (void)writeCaptureArtifact(root / "unknown", captures.hdr10, unknown); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
        CHECK(!std::filesystem::exists(root / "unknown") ||
            std::filesystem::is_empty(root / "unknown"));

        // Staged write + discard removes the additional temporaries too.
        const PendingCaptureImage pending =
            writeCaptureImage(root / "discard", captures.hdr10, metadata);
        CHECK(pending.additionalImages.size() == 2);
        discardCaptureImage(pending);
        CHECK(std::filesystem::is_empty(root / "discard"));
        return true;
    }

} // namespace

int main() {
    struct TestCase {
        const char* name;
        bool (*run)();
    };

    constexpr TestCase tests[] = {
        { "Half-float conversion", testHalfConversion },
        { "HDR encoding from capture metadata", testEncodingFromMetadata },
        { "scRGB and HDR10 captures convert to the same nits", testTransportConversionAgreement },
        { "PNG-PQ structure, CRC, Adler-32, metadata and stb read-back", testPngStructureAndStbReadBack },
        { "PNG-PQ clamps out-of-range and nonfinite samples", testPngClampsOutOfRange },
        { "JPEG XR scRGB half-float round trip", testJpegXrRoundTrip },
        { "SDR sRGB PNG (M9c C3 screenshots)", testSrgbPng },
        { "Writers are deterministic", testDeterminism },
        { "Capture artifact additional images", testCaptureArtifactAdditionalImages },
    };

    std::filesystem::remove_all(testRoot());
    size_t failures = 0;
    for (const TestCase& test : tests) {
        try {
            if (test.run()) {
                std::cout << "[PASS] " << test.name << '\n';
            }
            else {
                ++failures;
                std::cerr << "[FAIL] " << test.name << '\n';
            }
        }
        catch (const std::exception& exception) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << exception.what() << '\n';
        }
    }
    if (failures == 0) std::filesystem::remove_all(testRoot());

    constexpr size_t testCount = sizeof(tests) / sizeof(tests[0]);
    std::cout << testCount - failures << '/' << testCount << " tests passed\n";
    return failures == 0 ? 0 : 1;
}
