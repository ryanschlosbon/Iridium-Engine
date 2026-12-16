// M9c C2: checks that the GPU output pass equals the CPU evaluation of the same
// operator. It takes a frame's scene-linear capture (the output pass's input,
// `--capture-point scene`) and its final capture (`final-sdr` TGA, or the FP16
// `final-output` PFM of an HDR transport), applies exposure and the pinned ACES 2
// LUT through the CPU tetrahedral sampler (the shader's twin), encodes as
// output.frag does, and reports the difference per pixel. Bloom, TAA, overlays and
// dither must be off on the captured route (they are on the pinned route).
//
//   IridiumColorVerify --scene S.pfm --final F.tga --transport sdr --exposure-ev 1.5 \
//       [--lut assets/color/aces2_rec709_100nit_srgb_128.irlt] [--json out.json]
//   IridiumColorVerify --scene S.pfm --final F.pfm --transport hdr10|scrgb \
//       --exposure-ev 1.5 --paper-white 203 --peak 1000 [--lut ...]
//   --generated [--gamut-edge smooth|academy]: instead of a pinned file, the engine's
//       generated LUT (OutputLutService: 192^3 RGBA16F, shaper fitted, at --peak for
//       HDR), baked exactly as the engine bakes it (M9c C3).
//   --operator aces2|neutral|agx|pbr-neutral [--reference-white NITS] [--neutral-gamut-start F]
//       [--neutral-gamut-focus F] [--grade-file PATH]:
//       the operator the generated LUT bakes (M9c C4; implies --generated for neutral).
#include "capture/PfmImage.h"
#include "capture/TgaImage.h"
#include "renderer/color/AcesOutputLut.h"
#include "renderer/color/ColorGrade.h"
#include "renderer/color/OutputTransformConfig.h"
#include "renderer/color/SceneColor.h"
#ifdef IRIDIUM_COLOR_VERIFY_GENERATED
#include "app/OutputLutService.h"
#include "app/ProjectSettingsFile.h"
#include "core/tasks/TaskSystem.h"
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

    // M9c C5: grade files through the engine's reader (the qualification build).
    Iridium::Color::ColorGrade readGradeFile(const std::string& path,
        std::shared_ptr<const Iridium::Color::ColorLut>& lut) {
#ifdef IRIDIUM_COLOR_VERIFY_GENERATED
        Iridium::Color::ColorGrade grade{};
        std::string diagnostic;
        if (!Iridium::loadColorGradeFile(path, grade, diagnostic, &lut))
            throw std::runtime_error(diagnostic);
        return grade;
#else
        (void)path;
        (void)lut;
        throw std::runtime_error("grade files need the qualification build");
#endif
    }

    struct Options {
        fs::path scene;
        fs::path final;
        std::string transport = "sdr";
        double exposureEv = 0.0;
        double paperWhite = 203.0;
        double peak = 1000.0;
        std::optional<fs::path> lut;
        std::optional<fs::path> json;
        bool generated = false;
        bool academyExactGamutEdge = false;
        bool neutral = false;
        Iridium::Color::OutputOperator op = Iridium::Color::OutputOperator::Aces2;
        float referenceWhite = 203.0f;
        float neutralGamutStart = 0.8f;
        float neutralGamutFocus = 1.0f;   // the engine default (owner gate 2)
        Iridium::Color::ColorGrade grade{};   // M9c C5 (--grade-file)
        Iridium::Color::ColorGrade volumeGrade{};   // M9c C5b (--volume-grade-file)
        std::shared_ptr<const Iridium::Color::ColorLut> gradeLut;    // M9c C5c ("lut_file")
        std::shared_ptr<const Iridium::Color::ColorLut> volumeLut;
        bool foldVolumeGrade = false;
        bool dithered = false;   // M9c C6: the SDR capture carries final-output dither   // M9c C5e: the volume grade baked into the table
    };

    Options parse(int argc, char** argv) {
        Options options;
        for (int i = 1; i < argc; ++i) {
            const std::string option = argv[i];
            const auto value = [&]() -> std::string {
                if (i + 1 >= argc) throw std::runtime_error(option + " requires a value");
                return argv[++i];
            };
            if (option == "--scene") options.scene = value();
            else if (option == "--final") options.final = value();
            else if (option == "--transport") options.transport = value();
            else if (option == "--exposure-ev") options.exposureEv = std::stod(value());
            else if (option == "--paper-white") options.paperWhite = std::stod(value());
            else if (option == "--peak") options.peak = std::stod(value());
            else if (option == "--lut") options.lut = fs::path(value());
            else if (option == "--json") options.json = fs::path(value());
            else if (option == "--generated") options.generated = true;
            else if (option == "--gamut-edge") options.academyExactGamutEdge = value() == "academy";
            else if (option == "--operator") {
                const std::string name = value();
                using Iridium::Color::OutputOperator;
                if (name == "aces2") options.op = OutputOperator::Aces2;
                else if (name == "neutral") options.op = OutputOperator::IridiumNeutral;
                else if (name == "agx") options.op = OutputOperator::AgX;
                else if (name == "pbr-neutral") options.op = OutputOperator::KhronosPbrNeutral;
                else throw std::runtime_error("--operator must be aces2, neutral, agx or pbr-neutral");
                options.neutral = options.op != OutputOperator::Aces2;
                if (options.neutral) options.generated = true;
            }
            else if (option == "--reference-white") options.referenceWhite = std::stof(value());
            else if (option == "--neutral-gamut-start") options.neutralGamutStart = std::stof(value());
            else if (option == "--neutral-gamut-focus") options.neutralGamutFocus = std::stof(value());
            else if (option == "--dithered") {
                // Dither moves a code by up to one step: the SDR threshold becomes
                // 1.6 codes, and the signed means (bias; away from black and white,
                // where the clamp skews it) are reported.
                options.dithered = true;
            }
            else if (option == "--fold-volume-grade") {
                // The engine's settled-grade fold: the volume grade is in the table.
                options.foldVolumeGrade = true;
                options.generated = true;
            }
            else if (option == "--volume-grade-file") {
                // The volume grade the output pass evaluates per pixel before the LUT
                // (the engine's grade-file reader; C5c: with its "lut_file").
                options.volumeGrade = readGradeFile(value(), options.volumeLut);
            }
            else if (option == "--grade-file") {
                // The engine's --grade-file (ProjectSettingsFile loadColorGradeFile).
                options.grade = readGradeFile(value(), options.gradeLut);
                options.generated = true;
            }
            else throw std::runtime_error("Unknown option " + option);
        }
        if (options.scene.empty() || options.final.empty())
            throw std::runtime_error("--scene and --final are required");
        if (options.transport != "sdr" && options.transport != "hdr10" &&
            options.transport != "scrgb")
            throw std::runtime_error("--transport must be sdr, hdr10 or scrgb");
        return options;
    }

    // Percentile of absolute differences (sorted copy).
    double percentile(std::vector<double> values, double fraction) {
        if (values.empty()) return 0.0;
        const size_t index = static_cast<size_t>(fraction * static_cast<double>(values.size() - 1));
        std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(index), values.end());
        return values[index];
    }

} // namespace

int main(int argc, char** argv) {
    try {
        const Options options = parse(argc, argv);
        const bool sdr = options.transport == "sdr";
        const fs::path lutPath = options.lut.value_or(sdr
            ? fs::path("assets/color/aces2_rec709_100nit_srgb_128.irlt")
            : fs::path("assets/color/aces2_p3d65_1000nit_rec2100_pq_128.irlt"));
        Iridium::Color::AcesOutputLut lut;
        if (options.generated) {
#ifdef IRIDIUM_COLOR_VERIFY_GENERATED
            Iridium::Tasks::TaskSystem tasks(Iridium::Tasks::TaskSystemConfig{ .workerThreadCount = 8 });
            lut = Iridium::OutputLutService::bakeNow({ .mode = Iridium::OutputLutMode::Generated,
                .hdr = !sdr, .peakNits = static_cast<float>(options.peak),
                .academyExactGamutEdge = options.academyExactGamutEdge,
                .outputOperator = options.op,
                .referenceWhiteNits = options.referenceWhite,
                .gamutCompressionStart = options.neutralGamutStart,
                .gamutCompressionFocus = options.neutralGamutFocus,
                .grade = options.grade, .gradeLut = options.gradeLut,
                .volumeGrade = options.foldVolumeGrade ? options.volumeGrade : Iridium::Color::ColorGrade{},
                .volumeGradeLut = options.foldVolumeGrade ? options.volumeLut : nullptr }, &tasks);
            std::cout << "generated LUT " << lut.size << "^3 " << (lut.halfPrecision() ? "RGBA16F" : "RGBA32F")
                << ", shaper top 2^" << lut.maximumLog2 << '\n';
#else
            throw std::runtime_error("--generated needs the qualification build");
#endif
        }
        else {
            lut = Iridium::Color::loadAcesOutputLut(lutPath);
        }
        const Iridium::PfmImage scene = Iridium::readPfm(options.scene);
        const float exposure = std::exp2(static_cast<float>(options.exposureEv));
        // M9c C5b: the per-pixel volume grade, as the output pass applies it.
        const Iridium::Color::GradeShaderParameters volumeGrade =
            Iridium::Color::ColorGradeFunction(options.volumeGrade, options.volumeLut).shaderParameters();
        const bool volumeGraded = !options.volumeGrade.isIdentity() && !options.foldVolumeGrade;
        const auto expose = [&](size_t pixel) {
            glm::vec3 v(scene.rgb32f[pixel * 3] * exposure, scene.rgb32f[pixel * 3 + 1] * exposure,
                scene.rgb32f[pixel * 3 + 2] * exposure);
            if (volumeGraded)
                v = Iridium::Color::applyGradeShaderParameters(volumeGrade, v, options.volumeLut.get());
            return std::array<float, 3>{ v.x, v.y, v.z };
        };

        std::vector<double> errors;   // per channel: 8-bit codes (SDR) or relative (HDR)
        double maximum = 0.0;
        size_t worstPixel = 0;
        size_t pixels = static_cast<size_t>(scene.width) * scene.height;
        errors.reserve(pixels * 3);
        size_t overOne = 0;
        double signedSum = 0.0;   // M9c C6: actual - expected (SDR)
        double interiorSignedSum = 0.0;   // ...away from black and white (no clamp)
        size_t interiorCount = 0;
        if (sdr) {
            const Iridium::TgaImage final = Iridium::readTga(options.final);
            if (final.width != scene.width || final.height != scene.height)
                throw std::runtime_error("scene and final sizes differ");
            for (size_t pixel = 0; pixel < pixels; ++pixel) {
                const std::array<float, 3> exposed = expose(pixel);
                const auto encoded = Iridium::Color::sampleAcesOutputLutEncoded(lut, exposed);
                for (int channel = 0; channel < 3; ++channel) {
                    // output.frag writes decodeSrgb(encoded) to an sRGB attachment,
                    // which re-encodes: the stored code is the encoded value.
                    const double expected = std::clamp(static_cast<double>(encoded[channel]),
                        0.0, 1.0) * 255.0;
                    const int bgra = 2 - channel;   // TGA is BGRA
                    const double actual = static_cast<double>(std::to_integer<uint8_t>(
                        final.bgra8[pixel * 4 + static_cast<size_t>(bgra)]));
                    const double error = std::abs(actual - expected);
                    signedSum += actual - expected;
                    if (expected >= 2.0 && expected <= 253.0) {
                        interiorSignedSum += actual - expected;
                        ++interiorCount;
                    }
                    errors.push_back(error);
                    // Dithered: one dither step on top of the undithered tolerance.
                    if (error > (options.dithered ? 1.6 : 1.0)) ++overOne;
                    if (error > maximum) { maximum = error; worstPixel = pixel; }
                }
            }
        }
        else {
            const Iridium::PfmImage final = Iridium::readPfm(options.final);
            if (final.width != scene.width || final.height != scene.height)
                throw std::runtime_error("scene and final sizes differ");
            for (size_t pixel = 0; pixel < pixels; ++pixel) {
                const std::array<float, 3> exposed = expose(pixel);
                const auto encoded = Iridium::Color::sampleAcesOutputLutEncoded(lut, exposed);
                Iridium::Color::Rgb nits{ Iridium::Color::decodeSt2084ToNits(encoded[0]),
                    Iridium::Color::decodeSt2084ToNits(encoded[1]),
                    Iridium::Color::decodeSt2084ToNits(encoded[2]) };
                if (options.transport == "scrgb")
                    nits = Iridium::Color::linearRec2020ToLinearSrgb(nits);
                const double values[3]{ nits.r, nits.g, nits.b };
                for (int channel = 0; channel < 3; ++channel) {
                    const double expected = (std::min)(values[channel], options.peak) /
                        options.paperWhite;
                    const double actual = final.rgb32f[pixel * 3 + static_cast<size_t>(channel)];
                    // Relative to the larger of the value and 1/1024 of paper white
                    // (FP16 output precision is about 2^-11 relative).
                    const double error = std::abs(actual - expected) /
                        (std::max)(std::abs(expected), 1.0 / 1024.0);
                    errors.push_back(error);
                    if (error > 2.0 / 1024.0) ++overOne;
                    if (error > maximum) { maximum = error; worstPixel = pixel; }
                }
            }
        }
        double sum = 0.0;
        for (double error : errors) sum += error;
        const nlohmann::ordered_json report{
            { "scene", options.scene.generic_string() },
            { "final", options.final.generic_string() },
            { "transport", options.transport },
            { "lut", lutPath.generic_string() },
            { "exposure_ev", options.exposureEv },
            { "paper_white_nits", options.paperWhite },
            { "peak_nits", options.peak },
            { "unit", sdr ? "8-bit code" : "relative (floor 1/1024 of paper white)" },
            { "pixels", pixels },
            { "mean", errors.empty() ? 0.0 : sum / static_cast<double>(errors.size()) },
            { "mean_signed", errors.empty() ? 0.0 : signedSum / static_cast<double>(errors.size()) },
            { "mean_signed_interior", interiorCount == 0 ? 0.0
                : interiorSignedSum / static_cast<double>(interiorCount) },
            { "dithered", options.dithered },
            { "p99", percentile(errors, 0.99) },
            { "p9999", percentile(errors, 0.9999) },
            { "max", maximum },
            { "worst_pixel", { worstPixel % scene.width, worstPixel / scene.width } },
            { sdr ? "channels_over_1_code" : "channels_over_2_fp16_ulp", overOne },
        };
        std::cout << report.dump(2) << '\n';
        if (options.json) {
            std::ofstream out(*options.json, std::ios::binary);
            out << report.dump(2) << '\n';
        }
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << "IridiumColorVerify: " << error.what() << '\n';
        return 1;
    }
}
