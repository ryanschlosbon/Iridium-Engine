// M9c C3: the screenshot command's pure helpers (app/OutputScreenshots): file
// stems, the conversion of backend pixels to writer captures, and the files
// and sidecar written for SDR and HDR transports (decoded back with stb_image
// and WIC). The device path is covered by VulkanBackendFrameTests.
#include "app/OutputScreenshots.h"
#include "capture/HdrImageWriters.h"

#include <nlohmann/json.hpp>
#include <stb_image.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

using namespace Iridium;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (false)

namespace {

    std::filesystem::path testRoot() {
        return std::filesystem::current_path() / "output_screenshot_test_output";
    }

    std::vector<uint8_t> readBytes(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    }

    bool testStem() {
        std::tm local{};
        local.tm_year = 2026 - 1900;
        local.tm_mon = 11;
        local.tm_mday = 14;
        local.tm_hour = 9;
        local.tm_min = 5;
        local.tm_sec = 7;
        local.tm_isdst = -1;
        const auto time = std::chrono::system_clock::from_time_t(std::mktime(&local)) +
            std::chrono::milliseconds(42);
        CHECK(outputScreenshotStem(time, Color::OutputTransport::ScRgb) ==
            "iridium-20261214-090507-042-scrgb");
        CHECK(outputScreenshotStem(time, Color::OutputTransport::Hdr10Pq) ==
            "iridium-20261214-090507-042-hdr10");
        CHECK(outputScreenshotStem(time, Color::OutputTransport::SdrSrgb) ==
            "iridium-20261214-090507-042-sdr");
        return true;
    }

    bool testCaptureConversion() {
        // FP16 widens exactly to RGBA32F display-linear HDR.
        const std::array<uint16_t, 8> halves{ floatToHalfBits(1.0f), floatToHalfBits(-0.25f),
            floatToHalfBits(12.5f), 0x3c00u, floatToHalfBits(0.0001f),
            floatToHalfBits(65504.0f), floatToHalfBits(0.5f), 0x3c00u };
        OutputScreenshotImage hdr{ .requestId = 9, .width = 2, .height = 1,
            .format = OutputScreenshotPixelFormat::Rgba16Float,
            .transport = Color::OutputTransport::ScRgb,
            .pixels = std::as_bytes(std::span(halves)) };
        const FrameCapture wide = outputScreenshotCapture(hdr);
        CHECK(wide.captureId == 9);
        CHECK(wide.pixelFormat == FrameCapturePixelFormat::Rgba32Float);
        CHECK(wide.colorDomain == FrameCaptureColorDomain::DisplayLinearHdr);
        CHECK(wide.rowPitchBytes == 32u && wide.pixels.size() == 32u);
        for (size_t index = 0; index < halves.size(); ++index) {
            float value = 0.0f;
            std::memcpy(&value, wide.pixels.data() + index * 4u, 4u);
            CHECK(value == halfBitsToFloat(halves[index]));
        }

        // 8-bit SDR stays as is, with its channel order.
        const std::array<uint8_t, 8> bytes{ 1, 2, 3, 255, 4, 5, 6, 255 };
        OutputScreenshotImage sdr{ .width = 1, .height = 2,
            .format = OutputScreenshotPixelFormat::Bgra8Srgb,
            .pixels = std::as_bytes(std::span(bytes)) };
        const FrameCapture narrow = outputScreenshotCapture(sdr);
        CHECK(narrow.pixelFormat == FrameCapturePixelFormat::Bgra8Srgb);
        CHECK(narrow.colorDomain == FrameCaptureColorDomain::DisplayEncodedSdr);
        CHECK(narrow.rowPitchBytes == 4u);
        CHECK(std::memcmp(narrow.pixels.data(), bytes.data(), bytes.size()) == 0);

        // Truncated pixels are rejected.
        sdr.pixels = sdr.pixels.first(7);
        bool rejected = false;
        try { (void)outputScreenshotCapture(sdr); }
        catch (const std::invalid_argument&) { rejected = true; }
        CHECK(rejected);
        return true;
    }

    nlohmann::json readJson(const std::filesystem::path& path) {
        std::ifstream input(path);
        return nlohmann::json::parse(input);
    }

    bool testSdrFiles() {
        constexpr uint32_t width = 5, height = 3;
        std::vector<uint8_t> bgra;
        for (uint32_t pixel = 0; pixel < width * height; ++pixel)
            bgra.insert(bgra.end(), { uint8_t(pixel * 3), uint8_t(pixel * 5),
                uint8_t(pixel * 7), 255 });
        const OutputScreenshotImage image{ .requestId = 1, .width = width, .height = height,
            .format = OutputScreenshotPixelFormat::Bgra8Srgb,
            .transport = Color::OutputTransport::SdrSrgb,
            .paperWhiteNits = 203.0f, .peakNits = 1000.0f,
            .pixels = std::as_bytes(std::span(bgra)) };
        const OutputScreenshotSettings settings{ .exposureMode = ExposureMode::Manual,
            .manualExposureEv = 1.024, .antiAliasing = AntiAliasingMode::Taa,
            .bloom = true, .applicationFrameIndex = 77 };
        const std::filesystem::path root = testRoot() / "sdr";
        const OutputScreenshotResult result = writeOutputScreenshot(root, "shot", image,
            outputScreenshotCapture(image), settings);
        CHECK(result.succeeded);
        CHECK(result.files.size() == 2);
        CHECK(result.files[0] == root / "shot.png");
        CHECK(result.files[1] == root / "shot.json");
        CHECK(result.message.find("shot.png") != std::string::npos);

        const std::vector<uint8_t> file = readBytes(result.files[0]);
        int decodedWidth = 0, decodedHeight = 0, channels = 0;
        stbi_uc* decoded = stbi_load_from_memory(file.data(), int(file.size()),
            &decodedWidth, &decodedHeight, &channels, 3);
        CHECK(decoded != nullptr);
        bool same = decodedWidth == int(width) && decodedHeight == int(height);
        for (uint32_t pixel = 0; same && pixel < width * height; ++pixel)
            same = decoded[pixel * 3] == bgra[pixel * 4 + 2] &&
                decoded[pixel * 3 + 1] == bgra[pixel * 4 + 1] &&
                decoded[pixel * 3 + 2] == bgra[pixel * 4];
        stbi_image_free(decoded);
        CHECK(same);

        const nlohmann::json sidecar = readJson(result.files[1]);
        CHECK(sidecar["schema"] == "iridium.screenshot.v1");
        CHECK(sidecar["display"]["transport"] == "sdr");
        CHECK(sidecar["exposure"]["mode"] == "manual");
        CHECK(std::abs(sidecar["exposure"]["manual_ev"].get<double>() - 1.024) < 1e-6);
        CHECK(sidecar["anti_aliasing"] == "taa");
        CHECK(sidecar["bloom"] == true);
        CHECK(sidecar["application_frame_index"] == 77);
        CHECK(sidecar["image"]["width"] == width);
        CHECK(sidecar["files"].size() == 1);
        CHECK(sidecar["files"][0]["file"] == "shot.png");
        return true;
    }

    bool testHdrFiles() {
        // scRGB at paper white 80 nits: the JPEG XR holds the values exactly.
        constexpr uint32_t width = 4, height = 2;
        std::vector<uint16_t> halves;
        for (uint32_t pixel = 0; pixel < width * height; ++pixel)
            halves.insert(halves.end(), { floatToHalfBits(0.25f * float(pixel)),
                floatToHalfBits(1.0f), floatToHalfBits(-0.125f), 0x3c00u });
        const OutputScreenshotImage image{ .requestId = 2, .width = width, .height = height,
            .format = OutputScreenshotPixelFormat::Rgba16Float,
            .transport = Color::OutputTransport::ScRgb,
            .paperWhiteNits = 80.0f, .peakNits = 1000.0f,
            .pixels = std::as_bytes(std::span(halves)) };
        const std::filesystem::path root = testRoot() / "hdr";
        const FrameCapture capture = outputScreenshotCapture(image);
        const OutputScreenshotResult result = writeOutputScreenshot(root, "shot", image,
            capture, {});
        CHECK(result.succeeded);
        const size_t images = jpegXrSupported() ? 2u : 1u;
        CHECK(result.files.size() == images + 1u);
        CHECK(result.files.back() == root / "shot.json");
        if (jpegXrSupported()) {
            CHECK(result.files[0] == root / "shot.jxr");
            const JpegXrHalfImage decoded = readJpegXrHalf(result.files[0]);
            CHECK(decoded.width == width && decoded.height == height);
            for (size_t pixel = 0; pixel < width * height; ++pixel)
                for (size_t channel = 0; channel < 3; ++channel)
                    CHECK(decoded.rgbaHalf[pixel * 4 + channel] == halves[pixel * 4 + channel]);
        }
        // The PQ PNG decodes to the writer's codes for the same capture.
        const std::filesystem::path reference = root / "reference.png";
        (void)writeFrameCapturePngPq(reference, capture,
            HdrOutputEncoding{ HdrPrimaries::Rec709, 80.0, 1000.0 });
        CHECK(readBytes(reference) == readBytes(root / "shot.png"));
        const std::vector<uint8_t> file = readBytes(root / "shot.png");
        int decodedWidth = 0, decodedHeight = 0, channels = 0;
        stbi_us* decoded = stbi_load_16_from_memory(file.data(), int(file.size()),
            &decodedWidth, &decodedHeight, &channels, 3);
        CHECK(decoded != nullptr);
        stbi_image_free(decoded);
        CHECK(decodedWidth == int(width) && decodedHeight == int(height));

        const nlohmann::json sidecar = readJson(result.files.back());
        CHECK(sidecar["display"]["transport"] == "scrgb");
        CHECK(sidecar["display"]["capture_primaries"] == "rec709");
        CHECK(sidecar["display"]["paper_white_nits"] == 80.0);
        CHECK(sidecar["files"].size() == images);
        CHECK(sidecar["files"][images - 1]["summary"]["primaries"] == "rec2020");
        return true;
    }

    struct TestCase {
        const char* name;
        bool (*run)();
    };

} // namespace

int main() {
    constexpr TestCase tests[] = {
        { "File stem", testStem },
        { "Backend pixels to writer captures", testCaptureConversion },
        { "SDR files and sidecar", testSdrFiles },
        { "HDR files and sidecar", testHdrFiles },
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
