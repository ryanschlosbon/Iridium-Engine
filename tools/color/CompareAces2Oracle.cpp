// IridiumAces2Oracle: compares the engine-owned ACES 2 output transform with the
// pinned Academy/OCIO LUTs node by node (M9c C3, D-C3a).
//
//   IridiumAces2Oracle [--output <report.json>] [--lut-dir <dir>] [--worst <n>]
//
// Every node of each 128^3 LUT is evaluated from its exact input (the log2 shaper
// inverse of tools/color/BakeAces2Lut.py, rounded to float as PyOpenColorIO does) and
// compared in the encoded domain. Errors are reported overall and by region. Exit
// code 0 when both profiles meet the proposed oracle tolerance, 2 otherwise.

#include "renderer/color/Aces2.h"
#include "renderer/color/AcesOutputLut.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

    using namespace Iridium::Color;

    struct Profile {
        const char* name;
        const char* file;
        Aces2DisplayParameters parameters;
        Aces2Encoding encoding;
        double maxTolerance;
        double p99Tolerance;
    };

    // Matches shaper_inverse() in tools/color/BakeAces2Lut.py.
    double shaperInverse(double coordinate, double minimumLog2, double maximumLog2) {
        const double offset = std::pow(2.0, minimumLog2);
        const double span = std::log2(std::pow(2.0, maximumLog2) + offset) - minimumLog2;
        return std::max(0.0, std::pow(2.0, minimumLog2 + coordinate * span) - offset);
    }

    enum Region : int { Neutral, BeyondInputClamp, GamutBoundary, InsideGamut, RegionCount };
    constexpr std::array<const char*, RegionCount> RegionNames{
        "neutral_axis", "beyond_input_clamp", "near_gamut_boundary", "inside_gamut" };

    struct Stats {
        std::vector<float> errors;
        double sum = 0.0;
        double maximum = 0.0;
        uint64_t nodes = 0;

        void add(float e) {
            errors.push_back(e);
            sum += e;
            maximum = std::max(maximum, static_cast<double>(e));
        }

        [[nodiscard]] double percentile(double p) {
            if (errors.empty()) return 0.0;
            const size_t index = static_cast<size_t>(p * static_cast<double>(errors.size() - 1));
            std::nth_element(errors.begin(), errors.begin() + static_cast<std::ptrdiff_t>(index),
                errors.end());
            return errors[index];
        }

        [[nodiscard]] nlohmann::json report() {
            nlohmann::json j;
            j["nodes"] = nodes;
            j["max"] = maximum;
            j["p99"] = percentile(0.99);
            j["p99_9"] = percentile(0.999);
            j["mean"] = errors.empty() ? 0.0 : sum / static_cast<double>(errors.size());
            uint64_t over8bitHalf = 0;
            for (const float e : errors) over8bitHalf += e > 0.5f / 255.0f ? 1u : 0u;
            j["channels_over_half_8bit_code"] = over8bitHalf;
            return j;
        }
    };

    struct Worst {
        float error;
        std::array<uint32_t, 3> node;
        glm::vec3 input;
        glm::vec3 oracle;
        glm::vec3 engine;
        int region;
    };

    nlohmann::json vec(glm::vec3 v) { return { v.x, v.y, v.z }; }

    nlohmann::json compareProfile(const Profile& profile, const std::filesystem::path& lutDir,
        size_t worstCount, bool& pass) {
        const AcesOutputLut lut = loadAcesOutputLut(lutDir / profile.file);
        const uint32_t size = lut.size;

        const auto buildStart = std::chrono::steady_clock::now();
        const Aces2OutputTransform transform(profile.parameters);
        const auto buildEnd = std::chrono::steady_clock::now();
        Aces2DisplayParameters limitingParameters = profile.parameters;
        limitingParameters.encodingPrimaries = limitingParameters.limitingPrimaries;
        const Aces2OutputTransform limitingTransform(limitingParameters);
        const float inputClamp = transform.summary().forwardLimit;
        const float outputLimit = profile.parameters.peakLuminanceNits / 100.0f;

        std::vector<float> axis(size);
        for (uint32_t i = 0; i < size; ++i) {
            axis[i] = static_cast<float>(shaperInverse(static_cast<double>(i) /
                static_cast<double>(size - 1), lut.minimumLog2, lut.maximumLog2));
        }

        // Pass 1: timed engine evaluation, single thread.
        std::vector<glm::vec3> engine(static_cast<size_t>(size) * size * size);
        const auto evalStart = std::chrono::steady_clock::now();
        for (uint32_t y = 0; y < size; ++y) {
            for (uint32_t z = 0; z < size; ++z) {
                for (uint32_t x = 0; x < size; ++x) {
                    engine[(static_cast<size_t>(y) * size + z) * size + x] =
                        transform.evaluateEncoded({ axis[x], axis[y], axis[z] },
                            profile.encoding);
                }
            }
        }
        const auto evalEnd = std::chrono::steady_clock::now();
        // Display-linear only (no transfer function), same nodes, same thread.
        glm::vec3 checksum{ 0.0f };
        const auto linearStart = std::chrono::steady_clock::now();
        for (uint32_t y = 0; y < size; ++y) {
            for (uint32_t z = 0; z < size; ++z) {
                for (uint32_t x = 0; x < size; ++x) {
                    checksum += transform.evaluate({ axis[x], axis[y], axis[z] });
                }
            }
        }
        const auto linearEnd = std::chrono::steady_clock::now();

        Stats all;
        std::array<Stats, RegionCount> regions;
        std::vector<Worst> worst;
        uint64_t nonFinite = 0;
        // M9c C3: nodes where the oracle stores exact black for an input brighter
        // than 1 (never legitimate): the reference's NaN collapse at J = limitJMax,
        // which the engine resolves to white. Listed, excluded from the statistics.
        nlohmann::json singularities = nlohmann::json::array();
        for (uint32_t y = 0; y < size; ++y) {
            for (uint32_t z = 0; z < size; ++z) {
                for (uint32_t x = 0; x < size; ++x) {
                    const size_t node = (static_cast<size_t>(y) * size + z) * size + x;
                    const glm::vec3 input{ axis[x], axis[y], axis[z] };
                    const glm::vec3 oracle{ lut.rgba32f[node * 4], lut.rgba32f[node * 4 + 1],
                        lut.rgba32f[node * 4 + 2] };
                    const glm::vec3 ours = engine[node];
                    int region = InsideGamut;
                    if (x == y && y == z) {
                        region = Neutral;
                    }
                    else if (std::max({ input.x, input.y, input.z }) > inputClamp) {
                        region = BeyondInputClamp;
                    }
                    else {
                        const glm::vec3 limiting = limitingTransform.evaluate(input);
                        const float lo = std::min({ limiting.x, limiting.y, limiting.z });
                        const float hi = std::max({ limiting.x, limiting.y, limiting.z });
                        if (lo <= 1e-3f * outputLimit || hi >= 0.999f * outputLimit) {
                            region = GamutBoundary;
                        }
                    }
                    if (oracle == glm::vec3(0.0f) &&
                        std::max({ input.x, input.y, input.z }) > 1.0f &&
                        std::isfinite(ours.x) && std::isfinite(ours.y) && std::isfinite(ours.z)) {
                        singularities.push_back({ { "node", { x, y, z } },
                            { "input_acescg", { input.x, input.y, input.z } },
                            { "engine", { ours.x, ours.y, ours.z } } });
                        continue;
                    }
                    float nodeError = 0.0f;
                    for (int c = 0; c < 3; ++c) {
                        if (!std::isfinite(ours[c])) ++nonFinite;
                        const float e = std::isfinite(ours[c])
                            ? std::abs(ours[c] - oracle[c]) : 1.0f;
                        all.add(e);
                        regions[region].add(e);
                        nodeError = std::max(nodeError, e);
                    }
                    ++all.nodes;
                    ++regions[region].nodes;
                    if (worst.size() < worstCount || nodeError > worst.back().error) {
                        worst.push_back({ nodeError, { x, y, z }, input, oracle, ours, region });
                        std::sort(worst.begin(), worst.end(),
                            [](const Worst& a, const Worst& b) { return a.error > b.error; });
                        if (worst.size() > worstCount) worst.pop_back();
                    }
                }
            }
        }

        nlohmann::json report;
        report["profile"] = profile.name;
        report["lut"] = profile.file;
        report["peak_nits"] = profile.parameters.peakLuminanceNits;
        report["encoding"] = profile.encoding == Aces2Encoding::St2084Pq
            ? "st2084_rec2020" : "srgb_rec709";
        report["input_clamp_acescg"] = inputClamp;
        report["non_finite_channels"] = nonFinite;
        report["oracle_singularities_excluded"] = singularities;
        report["overall"] = all.report();
        for (int r = 0; r < RegionCount; ++r) {
            report["regions"][RegionNames[r]] = regions[r].report();
        }
        const double maxError = all.maximum;
        const double p99 = all.percentile(0.99);
        const bool profilePass = maxError <= profile.maxTolerance &&
            p99 <= profile.p99Tolerance && nonFinite == 0;
        report["tolerance"] = { { "max", profile.maxTolerance },
            { "p99", profile.p99Tolerance }, { "pass", profilePass } };
        nlohmann::json worstJson = nlohmann::json::array();
        for (const Worst& w : worst) {
            worstJson.push_back({ { "error", w.error },
                { "node", { w.node[0], w.node[1], w.node[2] } },
                { "acescg", vec(w.input) }, { "oracle", vec(w.oracle) },
                { "engine", vec(w.engine) }, { "region", RegionNames[w.region] } });
        }
        report["worst_nodes"] = worstJson;
        const double evalSeconds = std::chrono::duration<double>(evalEnd - evalStart).count();
        report["timing"] = {
            { "construct_ms", std::chrono::duration<double, std::milli>(
                buildEnd - buildStart).count() },
            { "evaluate_all_nodes_single_thread_s", evalSeconds },
            { "ns_per_evaluate_encoded", evalSeconds * 1e9 / static_cast<double>(engine.size()) },
            { "ns_per_evaluate_linear", std::chrono::duration<double, std::nano>(
                linearEnd - linearStart).count() / static_cast<double>(engine.size()) },
            { "linear_checksum", vec(checksum) },
        };
        pass = pass && profilePass;

        std::printf("%-28s max %.3e  p99 %.3e  p99.9 %.3e  mean %.3e  [%s]  "
            "eval %.2f s (%.0f ns/node), build %.2f ms\n",
            profile.name, maxError, p99, all.percentile(0.999),
            all.sum / static_cast<double>(all.errors.size()),
            profilePass ? "PASS" : "FAIL", evalSeconds,
            evalSeconds * 1e9 / static_cast<double>(engine.size()),
            std::chrono::duration<double, std::milli>(buildEnd - buildStart).count());
        if (!singularities.empty())
            std::printf("    oracle singularities excluded: %zu (oracle black for a bright input; engine resolves the J = limitJMax NaN)\n",
                singularities.size());
        for (int r = 0; r < RegionCount; ++r) {
            std::printf("    %-22s nodes %8llu  max %.3e  p99 %.3e  mean %.3e\n",
                RegionNames[r], static_cast<unsigned long long>(regions[r].nodes),
                regions[r].maximum, regions[r].percentile(0.99),
                regions[r].errors.empty() ? 0.0
                    : regions[r].sum / static_cast<double>(regions[r].errors.size()));
        }
        return report;
    }

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path output = "out/m9c/aces2_oracle_report.json";
    std::filesystem::path lutDir = std::filesystem::path(PROJECT_ROOT_DIR) / "assets/color";
    size_t worstCount = 12;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--output" && i + 1 < argc) output = argv[++i];
        else if (arg == "--lut-dir" && i + 1 < argc) lutDir = argv[++i];
        else if (arg == "--worst" && i + 1 < argc) worstCount = std::stoul(argv[++i]);
        else {
            std::cerr << "usage: IridiumAces2Oracle [--output report.json] [--lut-dir dir] "
                "[--worst n]\n";
            return 1;
        }
    }

    const std::array<Profile, 2> profiles{
        Profile{ "sdr-rec709-100-srgb", "aces2_rec709_100nit_srgb_128.irlt",
            Aces2DisplayParameters{ 100.0f, Aces2Gamut::Rec709, Aces2Gamut::Rec709,
                false, 1.0f, true },   // Academy-exact gamut edge (oracle)
            Aces2Encoding::SrgbPiecewise, 0.5 / 255.0, 1e-4 },
        Profile{ "hdr-p3d65-1000-rec2100-pq", "aces2_p3d65_1000nit_rec2100_pq_128.irlt",
            Aces2DisplayParameters{ 1000.0f, Aces2Gamut::P3D65, Aces2Gamut::Rec2020,
                false, 1.0f, true },
            Aces2Encoding::St2084Pq, 1.0 / 1023.0, 5e-5 },
    };

    bool pass = true;
    nlohmann::json report;
    report["schema"] = "iridium.aces2_oracle_report";
    report["schema_version"] = 1;
    report["node_input"] = "float32(shaper_inverse(i / (size - 1))) per BakeAces2Lut.py";
    report["error_domain"] = "absolute difference of encoded values, per channel";
    report["regions"] = {
        { "neutral_axis", "r == g == b nodes" },
        { "beyond_input_clamp", "any channel above the AP1 forward clamp (oracle clamped)" },
        { "near_gamut_boundary",
          "limiting RGB within 0.1% of zero or of peak (saturated or clipped)" },
        { "inside_gamut", "everything else" } };
    try {
        for (const Profile& profile : profiles) {
            report["profiles"].push_back(compareProfile(profile, lutDir, worstCount, pass));
        }
    }
    catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
    report["pass"] = pass;
    if (!output.parent_path().empty()) std::filesystem::create_directories(output.parent_path());
    std::ofstream(output) << report.dump(2) << '\n';
    std::printf("report: %s\n", output.generic_string().c_str());
    return pass ? 0 : 2;
}
