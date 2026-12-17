// Pinned colour-evaluation regressions (M9c C3, lane L-precision; ADR-0018 decisions
// 2, 4 and 7). The engine ACES 2 at the three engine configurations (HDR 1000 and
// 460 nits, P3-D65 limited, Rec.2100 PQ; SDR 100 nits Rec.709):
//  - the neutral axis stays neutral, directly and through the 128^3 LUT;
//  - mid grey and scene 1.0 land at their measured nits;
//  - neutral exposure ramps are monotonic;
//  - the ACES 2 JMh helpers agree with the transform (hue held where unclipped);
//  - the LUT helpers reproduce the engine bake and sampler exactly;
//  - the LUT precision gate: the 128^3 LUT's interpolation error against direct
//    evaluation stays within the bounds measured by IridiumColorEval's precision
//    study (out/m9c/color/engine-aces2), with margin.
// The bounds are robust (about 1.5-2x the measured values), not snapshots.

#include "LutPrecision.h"

#include "renderer/color/Aces2.h"
#include "renderer/color/AcesOutputLut.h"
#include "renderer/color/ColorScience.h"

#ifdef IRIDIUM_COLOR_EVAL_WITH_OUTPUT_LUT_SERVICE
#include "app/OutputLutService.h"
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

    using namespace Iridium;
    namespace ev = Iridium::ColorEval;
    namespace col = Iridium::Color;
    using F3 = std::array<float, 3>;

    int g_failures = 0;

    void check(bool condition, const std::string& what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++g_failures;
        }
    }

    struct SplitMix64 {
        uint64_t state;
        uint64_t next() noexcept {
            uint64_t z = (state += 0x9E3779B97F4A7C15ull);
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return z ^ (z >> 31);
        }
        double uniform() noexcept { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
    };

    float shaperInverse(double u) {
        return static_cast<float>(std::max(0.0, std::exp2(-10.0 + 26.0 * u) - std::exp2(-10.0)));
    }

    // Per configuration: the transform plus the frames needed for perceptual metrics.
    struct Config {
        ev::EngineAces2Config config;
        col::Aces2OutputTransform transform;
        col::Mat3 encodingToRec2020;
        col::Mat3 encodingToXyz;
        col::Mat3 encodingToLimiting;

        explicit Config(ev::EngineAces2Config c) : config(std::move(c)), transform(config.parameters) {
            const col::ColorPrimaries encoding = config.hdr ? col::Primaries::Rec2020 : col::Primaries::Rec709;
            const col::ColorPrimaries limiting = config.hdr ? col::Primaries::P3D65 : col::Primaries::Rec709;
            encodingToRec2020 = col::rgbToRgbMatrix(encoding, col::Primaries::Rec2020);
            encodingToXyz = col::rgbToXyzMatrix(encoding);
            encodingToLimiting = col::rgbToRgbMatrix(encoding, limiting);
        }

        [[nodiscard]] col::Vec3 nits(const F3& encoded) const {
            return { ev::decodeAces2EncodedToNits(encoded[0], config.encoding),
                ev::decodeAces2EncodedToNits(encoded[1], config.encoding),
                ev::decodeAces2EncodedToNits(encoded[2], config.encoding) };
        }
        [[nodiscard]] col::Vec3 ictcp(const F3& encoded) const {
            return col::rec2020NitsToIctcp(col::multiply(encodingToRec2020, nits(encoded)));
        }
        [[nodiscard]] col::Vec3 lab(const F3& encoded) const {
            return col::xyzToLab(col::multiply(encodingToXyz, nits(encoded)),
                col::xyToXyz(col::Whites::D65, 100.0));
        }
        // Delta E ITP (HDR) or CIEDE2000 (SDR) between two encoded values.
        [[nodiscard]] double deltaE(const F3& a, const F3& b) const {
            return config.hdr ? col::deltaEItp(ictcp(a), ictcp(b)) : col::deltaE2000(lab(a), lab(b));
        }
        [[nodiscard]] F3 direct(const F3& input) const {
            return ev::directEncodedClamped(transform, config.encoding, input);
        }
        [[nodiscard]] F3 lut(const F3& input, const ev::LutShape& shape = {}) const {
            return ev::sampleEngineLutOnDemand(transform, config.encoding, shape, input);
        }
        [[nodiscard]] double luminanceNits(const F3& encoded) const {
            return col::multiply(encodingToXyz, nits(encoded))[1];
        }
    };

    std::vector<Config> configs() {
        std::vector<Config> result;
        result.emplace_back(ev::engineHdrConfig(1000.0f));
        result.emplace_back(ev::engineHdrConfig(460.0f));
        result.emplace_back(ev::engineSdrConfig());
        return result;
    }

    double percentile(std::vector<double> values, double q) {
        std::sort(values.begin(), values.end());
        return values[static_cast<size_t>(q * static_cast<double>(values.size() - 1))];
    }

    // ------------------------------------------------------------------ tests

    void onDemandSamplerMatchesBakedLut() {
        const Config c(ev::engineHdrConfig(460.0f));
        SplitMix64 rng{ 0x5A3D1Eull };
        for (const ev::LutShape shape : { ev::LutShape{ 17, -10.0f, 16.0f },
            ev::LutShape{ 19, -10.0f, 11.58f } }) {
            const col::AcesOutputLut lut = ev::bakeEngineLut(c.transform, c.config.encoding, shape, 2);
            check(lut.size == shape.size && lut.rgba32f.size() == size_t{ shape.size } * shape.size * shape.size * 4,
                "baked LUT has the requested shape");
            const col::AcesOutputLut single = ev::bakeEngineLut(c.transform, c.config.encoding, shape, 1);
            check(std::memcmp(lut.rgba32f.data(), single.rgba32f.data(), lut.rgba32f.size() * sizeof(float)) == 0,
                "bake is independent of the thread count");
            bool identical = true;
            for (int i = 0; i < 3000; ++i) {
                const F3 input{ shaperInverse(rng.uniform()), shaperInverse(rng.uniform()),
                    shaperInverse(rng.uniform()) };
                const F3 a = col::sampleAcesOutputLutEncoded(lut, input);
                const F3 b = ev::sampleEngineLutOnDemand(c.transform, c.config.encoding, shape, input);
                identical = identical && std::memcmp(a.data(), b.data(), sizeof(a)) == 0;
            }
            check(identical, "on-demand sampler is bit-identical to the baked LUT and engine sampler");
        }
    }

#ifdef IRIDIUM_COLOR_EVAL_WITH_OUTPUT_LUT_SERVICE
    void bakeMatchesOutputLutService() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4 });
        const col::AcesOutputLut service = OutputLutService::bakeNow(
            { .mode = OutputLutMode::Generated, .hdr = true, .peakNits = 460.0f,
                .lutSize = 128, .fitShaperToInputClamp = false, .halfPrecision = false }, &tasks);
        const Config c(ev::engineHdrConfig(460.0f));
        const col::AcesOutputLut ours = ev::bakeEngineLut(c.transform, c.config.encoding, ev::LutShape{});
        check(service.size == ours.size && service.minimumLog2 == ours.minimumLog2 &&
            service.maximumLog2 == ours.maximumLog2 && service.rgba32f.size() == ours.rgba32f.size(),
            "evaluation bake has OutputLutService's shape");
        check(service.rgba32f.size() == ours.rgba32f.size() && std::memcmp(service.rgba32f.data(),
            ours.rgba32f.data(), ours.rgba32f.size() * sizeof(float)) == 0,
            "evaluation bake is byte-identical to OutputLutService::bakeNow (HDR 460)");
    }
#endif

    void neutralAxisStaysNeutral() {
        for (const Config& c : configs()) {
            double worstDirect = 0.0, worstLut = 0.0;
            for (int i = 0; i <= 176; ++i) {
                const float v = static_cast<float>(0.18 * std::exp2(-10.0 + i / 8.0));
                const F3 input{ v, v, v };
                const auto deviation = [&](const F3& encoded) {
                    const col::Vec3 itp = c.ictcp(encoded);
                    return 720.0 * std::hypot(0.5 * itp[1], itp[2]);
                };
                worstDirect = std::max(worstDirect, deviation(c.direct(input)));
                worstLut = std::max(worstLut, deviation(c.lut(input)));
            }
            std::cout << "  " << c.config.key << " neutral max dE ITP from neutral: direct "
                      << worstDirect << ", LUT " << worstLut << '\n';
            // Measured 0.0002 (HDR) and 0.0001 (SDR).
            check(worstDirect < 0.01, c.config.key + ": direct neutral axis stays neutral");
            check(worstLut < 0.01, c.config.key + ": LUT neutral axis stays neutral");
        }
    }

    void greyAndWhitePlacement() {
        // Displayed luminance of scene 0.18 and 1.0 (exposed ACEScg greys), measured
        // with IridiumColorEval at C3; +-1%. ACES 2 places grey and diffuse white by
        // its peak-dependent tone scale, not at a fixed reference white.
        struct Expected { const char* key; double grey; double white; };
        const std::array<Expected, 3> expected{ { { "hdr1000", 14.51, 106.56 },
            { "hdr460", 13.03, 86.87 }, { "sdr100", 10.00, 45.76 } } };
        size_t k = 0;
        for (const Config& c : configs()) {
            const double grey = c.luminanceNits(c.direct({ 0.18f, 0.18f, 0.18f }));
            const double white = c.luminanceNits(c.direct({ 1.0f, 1.0f, 1.0f }));
            std::cout << "  " << c.config.key << " grey " << grey << " nits, scene 1.0 " << white << " nits\n";
            const Expected& e = expected[k++];
            check(std::abs(grey / e.grey - 1.0) < 0.01, c.config.key + ": mid grey placement");
            check(std::abs(white / e.white - 1.0) < 0.01, c.config.key + ": scene 1.0 placement");
        }
    }

    void neutralRampsMonotonic() {
        for (const Config& c : configs()) {
            bool monotonicDirect = true, monotonicLut = true, rising = true;
            double previousDirect = -1.0, previousLut = -1.0;
            const double peak = c.config.parameters.peakLuminanceNits;
            // At the peak the encoded channels sit at 1.0 within float rounding.
            const double noise = 1.0e-5 * peak;
            for (int i = 0; i <= 448; ++i) {
                const float v = static_cast<float>(0.18 * std::exp2(-12.0 + i / 16.0));
                const double d = c.luminanceNits(c.direct({ v, v, v }));
                const double l = c.luminanceNits(c.lut({ v, v, v }));
                monotonicDirect = monotonicDirect && d >= previousDirect - noise;
                monotonicLut = monotonicLut && l >= previousLut - noise;
                // Strictly rising until the tone scale reaches the peak.
                if (previousDirect >= 0.0 && previousDirect < 0.999 * peak) rising = rising && d > previousDirect;
                previousDirect = d;
                previousLut = l;
            }
            check(monotonicDirect, c.config.key + ": direct neutral ramp monotonic");
            check(rising, c.config.key + ": direct neutral ramp strictly rising below the peak");
            check(monotonicLut, c.config.key + ": LUT neutral ramp monotonic");
            check(previousDirect > 0.99 * peak && previousDirect <= peak * 1.0001,
                c.config.key + ": ramp reaches the peak and stays within it");
        }
    }

    void jmhHelpersAgreeWithTransform() {
        const glm::vec3 grey = col::aces2InputJMh({ 0.18f, 0.18f, 0.18f });
        check(grey.y < 1.0e-3f && grey.x > 0.0f, "ACEScg grey has no JMh colourfulness");
        for (const Config& c : configs()) {
            double worst = 0.0;
            for (int h = 0; h < 24; ++h) {
                // Rec.709-ish moderate saturation at mid grey: inside every limiting
                // gamut, so the transform holds the JMh hue exactly.
                const double hue = 15.0 * h;
                const double r = 0.5 + 0.25 * std::cos(hue * 3.14159265358979 / 180.0);
                const double g = 0.5 + 0.25 * std::cos((hue - 120.0) * 3.14159265358979 / 180.0);
                const double b = 0.5 + 0.25 * std::cos((hue + 120.0) * 3.14159265358979 / 180.0);
                const col::Rgb acesCg = col::linearSrgbToAcesCg({ 0.36 * r, 0.36 * g, 0.36 * b });
                const glm::vec3 input(static_cast<float>(acesCg.r), static_cast<float>(acesCg.g),
                    static_cast<float>(acesCg.b));
                const glm::vec3 linear = c.transform.evaluate(input);
                const col::Vec3 limiting = col::multiply(c.encodingToLimiting,
                    col::Vec3{ linear.x, linear.y, linear.z });
                const glm::vec3 out = col::aces2RgbToJMh({ static_cast<float>(limiting[0]),
                    static_cast<float>(limiting[1]), static_cast<float>(limiting[2]) },
                    c.config.parameters.limitingPrimaries);
                const glm::vec3 in = col::aces2InputJMh(input);
                worst = std::max(worst, std::abs(col::hueDifferenceDegrees(in.z, out.z)));
            }
            std::cout << "  " << c.config.key << " JMh hue held: max |dh| " << worst << " degrees\n";
            check(worst < 0.05, c.config.key + ": displayed JMh hue equals the input JMh hue (unclipped)");
        }
    }

    std::vector<F3> fixturePatches() {
        std::ifstream input(std::filesystem::path(PROJECT_ROOT_DIR) /
            "assets/benchmarks/m9c/color-manifest.v1.json");
        std::vector<F3> patches;
        if (!input) {
            check(false, "colour fixture manifest readable");
            return patches;
        }
        const nlohmann::json manifest = nlohmann::json::parse(input);
        for (const auto& fixture : manifest.at("fixtures")) {
            for (const auto& patch : fixture.at("color_evaluation").at("patches")) {
                const auto& v = patch.at("exposed_acescg");
                patches.push_back({ v[0].get<float>(), v[1].get<float>(), v[2].get<float>() });
            }
        }
        return patches;
    }

    // The LUT precision gate (ADR-0018 decision 7). Measured on 200,000 dense samples
    // (IridiumColorEval, 128^3 today): Delta E ITP p99 0.54 / 0.42 (HDR 1000 / 460),
    // fraction over 1 0.51% / 0.37%; CIEDE2000 p99 0.10 and fraction over 1 4.5e-5
    // (SDR); fixtures max 1.5 / 1.5 / 0.8. This test uses 6,000 dense samples, so it
    // gates p99 and the fraction over 1 (stable at that count) rather than p99.9.
    void lutPrecisionGate() {
        struct Bounds { double p99; double fractionOver1; double fixturesMax; double fittedFixturesMax; };
        const std::array<Bounds, 3> bounds{ { { 0.9, 0.012, 2.0, 1.25 }, { 0.8, 0.010, 2.0, 1.5 },
            { 0.2, 0.001, 1.2, 1.0 } } };
        const std::vector<F3> patches = fixturePatches();
        size_t k = 0;
        for (const Config& c : configs()) {
            const Bounds& bound = bounds[k++];
            SplitMix64 rng{ 0x1C0105EEDull ^ 0x9E5C1510ull };
            std::vector<double> errors;
            for (int i = 0; i < 6000; ++i) {
                const F3 input{ shaperInverse(rng.uniform()), shaperInverse(rng.uniform()),
                    shaperInverse(rng.uniform()) };
                errors.push_back(c.deltaE(c.direct(input), c.lut(input)));
            }
            const double p99 = percentile(errors, 0.99);
            const double over1 = static_cast<double>(std::count_if(errors.begin(), errors.end(),
                [](double e) { return e > 1.0; })) / static_cast<double>(errors.size());
            // The shaper fitted to the transform's input clamp (the study's zero-cost
            // improvement): same nodes and memory, finer cells.
            const ev::LutShape fitted{ 128, -10.0f, std::log2(c.transform.summary().forwardLimit) };
            double fixturesMax = 0.0, fittedMax = 0.0;
            for (const F3& patch : patches) {
                fixturesMax = std::max(fixturesMax, c.deltaE(c.direct(patch), c.lut(patch)));
                fittedMax = std::max(fittedMax, c.deltaE(c.direct(patch), c.lut(patch, fitted)));
            }
            std::cout << "  " << c.config.key << " 128^3 LUT vs direct: p99 " << p99 << ", over 1 "
                      << over1 << ", fixtures max " << fixturesMax << " (fitted shaper " << fittedMax << ")\n";
            check(p99 <= bound.p99, c.config.key + ": 128^3 LUT p99 error within the gate");
            check(over1 <= bound.fractionOver1, c.config.key + ": 128^3 LUT fraction over 1 within the gate");
            check(!patches.empty() && fixturesMax <= bound.fixturesMax,
                c.config.key + ": 128^3 LUT fixture patches within the gate");
            check(fittedMax <= bound.fittedFixturesMax,
                c.config.key + ": fitted-shaper LUT fixture patches within the gate");
        }
    }

} // namespace

int main() {
    std::cout << "onDemandSamplerMatchesBakedLut\n";
    onDemandSamplerMatchesBakedLut();
#ifdef IRIDIUM_COLOR_EVAL_WITH_OUTPUT_LUT_SERVICE
    std::cout << "bakeMatchesOutputLutService\n";
    bakeMatchesOutputLutService();
#endif
    std::cout << "neutralAxisStaysNeutral\n";
    neutralAxisStaysNeutral();
    std::cout << "greyAndWhitePlacement\n";
    greyAndWhitePlacement();
    std::cout << "neutralRampsMonotonic\n";
    neutralRampsMonotonic();
    std::cout << "jmhHelpersAgreeWithTransform\n";
    jmhHelpersAgreeWithTransform();
    std::cout << "lutPrecisionGate\n";
    lutPrecisionGate();
    if (g_failures) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "ColorEvaluationTests passed\n";
    return 0;
}
