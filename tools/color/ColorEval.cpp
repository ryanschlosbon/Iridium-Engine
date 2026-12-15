// IridiumColorEval (M9c C2): the colour-evaluation set of ADR-0018 decision 4.
//
// Evaluates output operators (ColorEvalOperator.h) at their display conditions, HDR
// reference first, and writes a deterministic JSON report plus a markdown summary:
//   a. hue drift along exposure sweeps (ICtCp, CIELAB, OKLab and ACES 2 JMh hue);
//   b. ColorChecker Classic reproduction under neutral light (Delta E ITP / 2000);
//   c. ramp smoothness and monotonicity (exposure, hue, chroma);
//   d. neutral-axis and gamut-boundary behaviour;
//   e. HDR/SDR agreement;
//   f. LUT interpolation error against direct evaluation of the same operator (the
//      engine ACES 2 baked as OutputLutService bakes against its direct evaluation),
//      plus the LUT precision study of ADR-0018 decision 7 (LutPrecisionStudy.cpp).
// Operators (HDR first): the engine ACES 2 evaluated directly and through its
// generated 128^3 LUT at HDR 1000 and 460 nits and SDR 100, and the pinned ACES 2
// LUTs (the C2 baseline).
// All sampling uses fixed seeds; the report carries no timestamps.

#include "ColorEvalOperator.h"
#include "LutPrecision.h"
#include "LutPrecisionStudy.h"

#include "renderer/color/AcesOutputLut.h"
#include "renderer/color/ColorScience.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <tuple>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

    namespace fs = std::filesystem;
    namespace col = Iridium::Color;
    namespace ev = Iridium::ColorEval;
    using Json = nlohmann::ordered_json;
    using col::Mat3;
    using col::Vec3;

    constexpr const char* Schema = "iridium.color_eval.v2";
    constexpr uint64_t DefaultSeed = 0x1C0105EEDull;

#ifdef PROJECT_ROOT_DIR
    const fs::path ProjectRoot = fs::path(PROJECT_ROOT_DIR);
#else
    const fs::path ProjectRoot = fs::current_path();
#endif

    void printUsage(std::ostream& output) {
        output <<
            "Usage: IridiumColorEval --out-dir DIR [options]\n"
            "\n"
            "Evaluates output operators (HDR reference condition first) and writes\n"
            "DIR/report.json and DIR/summary.md.\n"
            "\n"
            "Options:\n"
            "  --hdr-lut PATH        Pinned HDR LUT (default assets/color/aces2_p3d65_1000nit_rec2100_pq_128.irlt)\n"
            "  --sdr-lut PATH        Pinned SDR LUT (default assets/color/aces2_rec709_100nit_srgb_128.irlt)\n"
            "  --seed N              Sampling seed (default 0x1C0105EED)\n"
            "  --random-samples N    Dense random samples for LUT comparison (default 100000)\n"
            "  --gamut-samples N     Random AP1 samples for gamut-boundary checks (default 20000)\n"
            "  --node-stride N       LUT node stride for the node smoke check (default 2)\n"
            "  --manifest PATH       Colour fixture manifest (default assets/benchmarks/m9c/color-manifest.v1.json)\n"
            "  --precision-samples N Dense and gamut-edge samples per configuration for the\n"
            "                        LUT precision study (default 200000)\n"
            "  --threads N           LUT bake threads (default: hardware concurrency)\n"
            "  --no-precision        Skip the LUT precision study\n"
            "  --force               Overwrite existing report files\n";
    }

    // ------------------------------------------------------------ utilities

    struct SplitMix64 {
        uint64_t state;
        uint64_t next() noexcept {
            uint64_t z = (state += 0x9E3779B97F4A7C15ull);
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return z ^ (z >> 31);
        }
        double uniform() noexcept {
            return static_cast<double>(next() >> 11) * 0x1.0p-53;
        }
    };

    struct Stats {
        double max = 0.0;
        double p99 = 0.0;
        double p95 = 0.0;
        double mean = 0.0;
        size_t count = 0;
    };

    Stats summarize(std::vector<double> values) {
        Stats stats;
        stats.count = values.size();
        if (values.empty()) return stats;
        std::sort(values.begin(), values.end());
        double sum = 0.0;
        for (const double value : values) sum += value;
        stats.mean = sum / static_cast<double>(values.size());
        stats.max = values.back();
        stats.p99 = values[static_cast<size_t>(0.99 * static_cast<double>(values.size() - 1))];
        stats.p95 = values[static_cast<size_t>(0.95 * static_cast<double>(values.size() - 1))];
        return stats;
    }

    Json toJson(const Stats& stats) {
        return Json{ { "max", stats.max }, { "p99", stats.p99 }, { "p95", stats.p95 },
            { "mean", stats.mean }, { "count", stats.count } };
    }

    Json toJson(const Vec3& value) { return Json::array({ value[0], value[1], value[2] }); }

    Json toJson(const col::ColorPrimaries& p) {
        return Json{ { "red", { p.red.x, p.red.y } }, { "green", { p.green.x, p.green.y } },
            { "blue", { p.blue.x, p.blue.y } }, { "white", { p.white.x, p.white.y } } };
    }

    Vec3 scaled(const Vec3& value, double scale) {
        return { value[0] * scale, value[1] * scale, value[2] * scale };
    }

    std::string fixed(double value, int precision) {
        std::ostringstream stream;
        stream << std::fixed << std::setprecision(precision) << value;
        return stream.str();
    }

    // ------------------------------------------------------------ colour frames

    // Scene frame: ACEScg (D60) seen through a D65-adapted observer, matching the
    // engine's Bradford sRGB->ACEScg convention and ACES 2's D60-neutral -> D65 white.
    struct SceneFrame {
        Mat3 acesCgToXyzD65 = col::multiply(col::chromaticAdaptationMatrix(
            col::Whites::AcesD60, col::Whites::D65, col::AdaptationMethod::Bradford),
            col::rgbToXyzMatrix(col::Primaries::Ap1));
        Mat3 xyzD65ToAcesCg = col::inverse(acesCgToXyzD65);
        Vec3 ap1Luminance = col::rgbToXyzMatrix(col::Primaries::Ap1).rows[1];

        [[nodiscard]] double luminance(const Vec3& acesCg) const {
            return ap1Luminance[0] * acesCg[0] + ap1Luminance[1] * acesCg[1] +
                ap1Luminance[2] * acesCg[2];
        }
    };

    const SceneFrame& sceneFrame() {
        static const SceneFrame frame;
        return frame;
    }

    // Everything the measurements need about one displayed colour.
    struct Displayed {
        Vec3 nits{};        // encoding primaries, absolute
        Vec3 xyz{};         // absolute cd/m^2, D65
        Vec3 ictcp{};
        Vec3 lab{};         // relative to D65 x reference white
        Vec3 oklab{};       // XYZ / reference white
        Vec3 limiting{};    // limiting-primaries linear RGB, absolute
    };

    struct DisplayFrame {
        ev::DisplayCondition display;
        Mat3 encodingToXyz;
        Mat3 xyzToRec2020;
        Mat3 xyzToLimiting;
        Vec3 labWhite;
        col::ColourPrimaries aces2Limiting; // for the ACES 2 JMh hue

        explicit DisplayFrame(const ev::DisplayCondition& condition)
            : display(condition),
            encodingToXyz(col::rgbToXyzMatrix(condition.encodingPrimaries)),
            xyzToRec2020(col::xyzToRgbMatrix(col::Primaries::Rec2020)),
            xyzToLimiting(col::xyzToRgbMatrix(condition.limitingPrimaries)),
            labWhite(col::xyToXyz(col::Whites::D65, condition.referenceWhiteNits)),
            aces2Limiting(ev::toAces2Primaries(condition.limitingPrimaries)) {}

        // ACES 2 JMh of a displayed colour: its limiting-primaries RGB through the
        // transform's model adapted to the limiting white (where ACES 2 holds hue).
        [[nodiscard]] Vec3 jmh(const Displayed& d) const {
            const glm::vec3 v = col::aces2RgbToJMh({ static_cast<float>(d.limiting[0] / 100.0),
                static_cast<float>(d.limiting[1] / 100.0), static_cast<float>(d.limiting[2] / 100.0) },
                aces2Limiting);
            return { v.x, v.y, v.z };
        }

        [[nodiscard]] Displayed fromXyz(const Vec3& xyz) const {
            Displayed d;
            d.xyz = xyz;
            d.nits = col::multiply(col::inverse(encodingToXyz), xyz);
            d.ictcp = col::rec2020NitsToIctcp(col::multiply(xyzToRec2020, xyz));
            d.lab = col::xyzToLab(xyz, labWhite);
            d.oklab = col::xyzD65ToOklab(scaled(xyz, 1.0 / display.referenceWhiteNits));
            d.limiting = col::multiply(xyzToLimiting, xyz);
            return d;
        }

        [[nodiscard]] Displayed fromNits(const Vec3& nits) const {
            Displayed d = fromXyz(col::multiply(encodingToXyz, nits));
            d.nits = nits;
            return d;
        }
    };

    struct OperatorUnderTest {
        ev::EvalOperator op;
        DisplayFrame frame;
        Json source;
        std::string family; // HDR/SDR agreement pairs operators of one family

        [[nodiscard]] Displayed show(const Vec3& acesCg) const {
            return frame.fromNits(op.evaluateNits(acesCg));
        }
    };

    // ------------------------------------------------------------ test colours

    // HSV-style colour on the ACEScg (AP1) hexcone: value 1, saturation s, hue h.
    Vec3 hexconeColor(double hueDegrees, double saturation) {
        const double h = std::fmod(hueDegrees, 360.0) / 60.0;
        const int sector = static_cast<int>(std::floor(h)) % 6;
        const double f = h - std::floor(h);
        const double p = 1.0 - saturation;
        const double q = 1.0 - saturation * f;
        const double t = 1.0 - saturation * (1.0 - f);
        switch (sector) {
        case 0: return { 1.0, t, p };
        case 1: return { q, 1.0, p };
        case 2: return { p, 1.0, t };
        case 3: return { p, q, 1.0 };
        case 4: return { t, p, 1.0 };
        default: return { 1.0, p, q };
        }
    }

    // Base colour scaled to AP1 luminance `luminance`.
    Vec3 hueFamilyColor(double hueDegrees, double saturation, double luminance) {
        const Vec3 base = hexconeColor(hueDegrees, saturation);
        return scaled(base, luminance / sceneFrame().luminance(base));
    }

    constexpr int HueCount = 24;
    constexpr std::array<double, 4> SaturationLevels{ 0.25, 0.5, 0.75, 1.0 };
    constexpr double MidGrey = 0.18;

    // ColorChecker Classic (24 patches), CIE L*a*b* D50, 2-degree: X-Rite's published
    // values for charts manufactured after November 2014 ("ColorChecker24 - After
    // November 2014", as also carried by colour-science). Published measurement data.
    struct ChartPatch {
        const char* name;
        Vec3 labD50;
    };
    constexpr std::array<ChartPatch, 24> ColorChecker2014{ {
        { "dark skin", { 37.54, 14.37, 14.92 } },
        { "light skin", { 64.66, 19.27, 17.50 } },
        { "blue sky", { 49.32, -3.82, -22.54 } },
        { "foliage", { 43.46, -12.74, 22.72 } },
        { "blue flower", { 54.94, 9.61, -24.79 } },
        { "bluish green", { 70.48, -32.26, -0.37 } },
        { "orange", { 62.73, 35.83, 56.50 } },
        { "purplish blue", { 39.43, 10.75, -45.17 } },
        { "moderate red", { 50.57, 48.64, 16.67 } },
        { "purple", { 30.10, 22.54, -20.87 } },
        { "yellow green", { 71.77, -24.13, 58.19 } },
        { "orange yellow", { 71.51, 18.24, 67.37 } },
        { "blue", { 28.37, 15.42, -49.80 } },
        { "green", { 54.38, -39.72, 32.27 } },
        { "red", { 42.43, 51.05, 28.62 } },
        { "yellow", { 81.80, 2.67, 80.41 } },
        { "magenta", { 50.63, 51.28, -14.12 } },
        { "cyan", { 49.57, -29.71, -28.32 } },
        { "white 9.5", { 95.19, -1.03, 2.93 } },
        { "neutral 8", { 81.29, -0.57, 0.44 } },
        { "neutral 6.5", { 66.89, -0.75, -0.06 } },
        { "neutral 5", { 50.76, -0.13, 0.14 } },
        { "neutral 3.5", { 35.63, -0.46, -0.48 } },
        { "black 2", { 20.64, 0.07, -0.46 } },
    } };
    constexpr size_t GreyPatch = 21; // neutral 5
    // ICC PCS D50 white used for the chart's L*a*b*.
    constexpr Vec3 IccD50White{ 0.9642, 1.0, 0.8249 };

    struct ChartSample {
        const char* name;
        Vec3 xyzD65Relative; // reflectance-relative colorimetry, D65-adapted
        Vec3 sceneAcesCg;    // exposed scene value
    };

    std::vector<ChartSample> chartSamples(double* exposureOut) {
        const Mat3 adapt = col::chromaticAdaptationMatrix(IccD50White,
            col::xyToXyz(col::Whites::D65), col::AdaptationMethod::Bradford);
        std::vector<ChartSample> samples;
        for (const ChartPatch& patch : ColorChecker2014) {
            const Vec3 xyzD65 = col::multiply(adapt, col::labToXyz(patch.labD50, IccD50White));
            samples.push_back({ patch.name, xyzD65, {} });
        }
        // Expose so the neutral 5 patch has scene luminance 0.18.
        const double exposure = MidGrey / samples[GreyPatch].xyzD65Relative[1];
        for (ChartSample& sample : samples) {
            sample.sceneAcesCg = scaled(col::multiply(sceneFrame().xyzD65ToAcesCg,
                sample.xyzD65Relative), exposure);
        }
        if (exposureOut) *exposureOut = exposure;
        return samples;
    }

    // ------------------------------------------------------------ a. hue drift

    // A hue is defined only where the displayed colour has chroma: at least 3/720
    // (about 3 Delta E ITP units of Ct/Cp) and 10% of the sweep's largest chroma.
    constexpr double HueValidAbsoluteChroma = 3.0 / 720.0;
    constexpr double HueValidRelativeChroma = 0.10;
    constexpr double SweepMinStops = -8.0;
    constexpr double SweepMaxStops = 12.0;
    constexpr double SweepStep = 0.25;
    constexpr double CoreMinStops = -4.0;
    constexpr double CoreMaxStops = 3.0;

    Json evaluateHueDrift(const OperatorUnderTest& subject) {
        Json families = Json::array();
        struct Aggregate {
            std::vector<double> maxIctcp, maxLab, maxOklab, meanIctcp, coreMaxIctcp,
                renderOffset, maxJmh, meanJmh, jmhRenderOffset;
            double worst = 0.0;
            double worstHue = 0.0;
        };
        std::map<double, Aggregate> bySaturation;
        const int steps = static_cast<int>(std::lround((SweepMaxStops - SweepMinStops) /
            SweepStep));
        for (const double saturation : SaturationLevels) {
            Aggregate& aggregate = bySaturation[saturation];
            for (int hueIndex = 0; hueIndex < HueCount; ++hueIndex) {
                const double hue = 360.0 * hueIndex / HueCount;
                const Vec3 base = hueFamilyColor(hue, saturation, MidGrey);
                std::vector<Displayed> sweep;
                std::vector<double> stops;
                double maxChroma = 0.0;
                for (int i = 0; i <= steps; ++i) {
                    const double s = SweepMinStops + SweepStep * i;
                    stops.push_back(s);
                    sweep.push_back(subject.show(scaled(base, std::exp2(s))));
                    maxChroma = std::max(maxChroma, col::ictcpChroma(sweep.back().ictcp));
                }
                const size_t zero = static_cast<size_t>(std::lround(-SweepMinStops / SweepStep));
                const Displayed& reference = sweep[zero];
                const double refIctcp = col::ictcpHueDegrees(reference.ictcp);
                const double refLab = col::labToLch(reference.lab)[2];
                const double refOklab = col::labToLch(reference.oklab)[2];
                const double refJmh = subject.frame.jmh(reference)[2];
                std::vector<double> dI, dL, dO, dJ, coreI;
                for (size_t i = 0; i < sweep.size(); ++i) {
                    const double chroma = col::ictcpChroma(sweep[i].ictcp);
                    if (chroma < HueValidAbsoluteChroma ||
                        chroma < HueValidRelativeChroma * maxChroma) continue;
                    const double di = std::abs(col::hueDifferenceDegrees(refIctcp,
                        col::ictcpHueDegrees(sweep[i].ictcp)));
                    dI.push_back(di);
                    dL.push_back(std::abs(col::hueDifferenceDegrees(refLab,
                        col::labToLch(sweep[i].lab)[2])));
                    dO.push_back(std::abs(col::hueDifferenceDegrees(refOklab,
                        col::labToLch(sweep[i].oklab)[2])));
                    dJ.push_back(std::abs(col::hueDifferenceDegrees(refJmh,
                        subject.frame.jmh(sweep[i])[2])));
                    if (stops[i] >= CoreMinStops && stops[i] <= CoreMaxStops) coreI.push_back(di);
                }
                const Stats sI = summarize(dI), sL = summarize(dL), sO = summarize(dO),
                    sJ = summarize(dJ), sCore = summarize(coreI);
                // Rendering hue offset at 0 stops: OKLab hue of the scene colorimetry
                // (exposure-invariant) against the displayed OKLab hue.
                const double sceneOklabHue = col::labToLch(col::xyzD65ToOklab(
                    col::multiply(sceneFrame().acesCgToXyzD65, base)))[2];
                const double renderOffset = col::hueDifferenceDegrees(sceneOklabHue, refOklab);
                // ACES 2's own claim: displayed JMh hue (limiting model) equals the
                // input JMh hue (AP0 model) wherever the output is not clipped.
                const double sceneJmhHue = col::aces2InputJMh({ static_cast<float>(base[0]),
                    static_cast<float>(base[1]), static_cast<float>(base[2]) }).z;
                const double jmhOffset = col::hueDifferenceDegrees(sceneJmhHue, refJmh);
                // Highest exposure that still has a defined hue.
                double lastValidStops = SweepMinStops;
                for (size_t i = 0; i < sweep.size(); ++i) {
                    const double chroma = col::ictcpChroma(sweep[i].ictcp);
                    if (chroma >= HueValidAbsoluteChroma &&
                        chroma >= HueValidRelativeChroma * maxChroma) lastValidStops = stops[i];
                }
                families.push_back(Json{ { "hue_degrees", hue },
                    { "saturation", saturation },
                    { "scene_acescg_at_0_stops", toJson(base) },
                    { "valid_samples", sI.count },
                    { "last_valid_stops", lastValidStops },
                    { "ictcp_hue_drift_max", sI.max }, { "ictcp_hue_drift_mean", sI.mean },
                    { "ictcp_hue_drift_core_max", sCore.max },
                    { "cielab_hue_drift_max", sL.max }, { "cielab_hue_drift_mean", sL.mean },
                    { "oklab_hue_drift_max", sO.max }, { "oklab_hue_drift_mean", sO.mean },
                    { "jmh_hue_drift_max", sJ.max }, { "jmh_hue_drift_mean", sJ.mean },
                    { "oklab_render_hue_offset_at_0_stops", renderOffset },
                    { "jmh_render_hue_offset_at_0_stops", jmhOffset } });
                aggregate.maxIctcp.push_back(sI.max);
                aggregate.maxLab.push_back(sL.max);
                aggregate.maxOklab.push_back(sO.max);
                aggregate.meanIctcp.push_back(sI.mean);
                aggregate.coreMaxIctcp.push_back(sCore.max);
                aggregate.renderOffset.push_back(std::abs(renderOffset));
                aggregate.maxJmh.push_back(sJ.max);
                aggregate.meanJmh.push_back(sJ.mean);
                aggregate.jmhRenderOffset.push_back(std::abs(jmhOffset));
                if (sI.max > aggregate.worst) {
                    aggregate.worst = sI.max;
                    aggregate.worstHue = hue;
                }
            }
        }
        Json summary = Json::array();
        for (const auto& [saturation, aggregate] : bySaturation) {
            summary.push_back(Json{ { "saturation", saturation },
                { "ictcp_max_over_hues", summarize(aggregate.maxIctcp).max },
                { "ictcp_mean_of_per_hue_max", summarize(aggregate.maxIctcp).mean },
                { "ictcp_mean_of_per_hue_mean", summarize(aggregate.meanIctcp).mean },
                { "ictcp_core_max_over_hues", summarize(aggregate.coreMaxIctcp).max },
                { "ictcp_worst_hue_degrees", aggregate.worstHue },
                { "cielab_max_over_hues", summarize(aggregate.maxLab).max },
                { "cielab_mean_of_per_hue_max", summarize(aggregate.maxLab).mean },
                { "oklab_max_over_hues", summarize(aggregate.maxOklab).max },
                { "oklab_mean_of_per_hue_max", summarize(aggregate.maxOklab).mean },
                { "oklab_render_hue_offset_abs_max", summarize(aggregate.renderOffset).max },
                { "oklab_render_hue_offset_abs_mean", summarize(aggregate.renderOffset).mean },
                { "jmh_max_over_hues", summarize(aggregate.maxJmh).max },
                { "jmh_mean_of_per_hue_max", summarize(aggregate.maxJmh).mean },
                { "jmh_mean_of_per_hue_mean", summarize(aggregate.meanJmh).mean },
                { "jmh_render_hue_offset_abs_max", summarize(aggregate.jmhRenderOffset).max },
                { "jmh_render_hue_offset_abs_mean", summarize(aggregate.jmhRenderOffset).mean } });
        }
        return Json{
            { "definition", "Base colours on the ACEScg hexcone (24 hues x HSV saturation "
                "0.25/0.5/0.75/1.0), AP1 luminance 0.18 at 0 stops, swept -8..+12 stops in "
                "0.25-stop steps. Drift = |hue(sample) - hue(0 stops)| in degrees, over "
                "samples whose ICtCp chroma >= 3/720 and >= 10% of the sweep maximum. "
                "Core = -4..+3 stops. Render offset = displayed OKLab hue at 0 stops minus "
                "the scene colorimetric OKLab hue. JMh = the ACES 2 appearance model "
                "(Hellwig 2022 as modified for ACES 2): displayed hue from the "
                "limiting-primaries RGB through the model adapted to the limiting white "
                "(aces2RgbToJMh); JMh render offset = that hue at 0 stops minus the "
                "input's JMh hue (aces2InputJMh, AP0 model), which ACES 2 holds equal "
                "unless the output clips." },
            { "summary", summary }, { "families", families } };
    }

    // ------------------------------------------------------------ b. chart

    Json evaluateChart(const OperatorUnderTest& subject, Json& headline) {
        double exposure = 0.0;
        const std::vector<ChartSample> samples = chartSamples(&exposure);
        const double referenceWhite = subject.frame.display.referenceWhiteNits;
        std::vector<Displayed> targets, shown;
        for (const ChartSample& sample : samples) {
            targets.push_back(subject.frame.fromXyz(scaled(sample.xyzD65Relative,
                referenceWhite)));
            shown.push_back(subject.show(sample.sceneAcesCg));
        }
        const double anchor = targets[GreyPatch].xyz[1] /
            std::max(shown[GreyPatch].xyz[1], 1.0e-12);
        Json patches = Json::array();
        std::vector<double> itpAbs, itpAnchored, de00Abs, de00Anchored, itpAnchoredChromatic,
            de00AnchoredChromatic, hueShift, itpMatched, de00Matched;
        for (size_t i = 0; i < samples.size(); ++i) {
            const Displayed anchored = subject.frame.fromXyz(scaled(shown[i].xyz, anchor));
            // Per-patch luminance match: chromaticity-only error (tone scale removed).
            const Displayed matched = subject.frame.fromXyz(scaled(shown[i].xyz,
                targets[i].xyz[1] / std::max(shown[i].xyz[1], 1.0e-12)));
            const double a = col::deltaEItp(targets[i].ictcp, shown[i].ictcp);
            const double b = col::deltaEItp(targets[i].ictcp, anchored.ictcp);
            const double c = col::deltaE2000(targets[i].lab, shown[i].lab);
            const double d = col::deltaE2000(targets[i].lab, anchored.lab);
            const double e = col::deltaEItp(targets[i].ictcp, matched.ictcp);
            const double f = col::deltaE2000(targets[i].lab, matched.lab);
            itpMatched.push_back(e);
            de00Matched.push_back(f);
            itpAbs.push_back(a);
            itpAnchored.push_back(b);
            de00Abs.push_back(c);
            de00Anchored.push_back(d);
            const Vec3 targetLch = col::labToLch(targets[i].lab);
            const Vec3 anchoredLch = col::labToLch(anchored.lab);
            Json patch{ { "index", i + 1 }, { "name", samples[i].name },
                { "scene_acescg", toJson(samples[i].sceneAcesCg) },
                { "target_luminance_nits", targets[i].xyz[1] },
                { "displayed_luminance_nits", shown[i].xyz[1] },
                { "delta_e_itp", a }, { "delta_e_itp_grey_anchored", b },
                { "delta_e_2000", c }, { "delta_e_2000_grey_anchored", d },
                { "delta_e_itp_luminance_matched", e }, { "delta_e_2000_luminance_matched", f },
                { "target_lab", toJson(targets[i].lab) },
                { "displayed_lab_grey_anchored", toJson(anchored.lab) },
                { "chroma_ratio_grey_anchored",
                    targetLch[1] > 0.0 ? anchoredLch[1] / targetLch[1] : 0.0 } };
            if (i < 18) {
                itpAnchoredChromatic.push_back(b);
                de00AnchoredChromatic.push_back(d);
                const double shift = col::hueDifferenceDegrees(targetLch[2], anchoredLch[2]);
                hueShift.push_back(std::abs(shift));
                patch["cielab_hue_shift_grey_anchored"] = shift;
            }
            patches.push_back(patch);
        }
        const Displayed diffuseWhite = subject.show({ exposure, exposure, exposure });
        const bool hdr = subject.frame.display.isHdr();
        const Stats primaryAbs = summarize(hdr ? itpAbs : de00Abs);
        const Stats primaryAnchored = summarize(hdr ? itpAnchored : de00Anchored);
        const Stats primaryMatched = summarize(hdr ? itpMatched : de00Matched);
        headline["chart_luminance_matched_mean"] = primaryMatched.mean;
        headline["chart_luminance_matched_max"] = primaryMatched.max;
        headline["chart_metric"] = hdr ? "delta_e_itp" : "delta_e_2000";
        headline["chart_mean"] = primaryAbs.mean;
        headline["chart_max"] = primaryAbs.max;
        headline["chart_grey_anchored_mean"] = primaryAnchored.mean;
        headline["chart_grey_anchored_max"] = primaryAnchored.max;
        headline["chart_grey_anchor_scale"] = anchor;
        return Json{
            { "definition", "ColorChecker Classic 24 (X-Rite post-Nov-2014 CIE L*a*b* D50, "
                "ICC D50 white) adapted to D65 with Bradford; scene = D65 colorimetry -> "
                "ACEScg (Bradford D65->D60), exposed so neutral 5 has luminance 0.18. "
                "Target = relative colorimetry x reference white (100% diffuse white -> "
                "reference white). 'Grey-anchored' scales the displayed result so neutral "
                "5 matches its target luminance, isolating colour from tone placement. "
                "'Luminance-matched' scales each patch to its own target luminance, "
                "leaving only chromaticity error (tone scale and contrast removed). "
                "CIELAB uses D65 x reference white as white." },
            { "exposure", exposure },
            { "reference_white_nits", referenceWhite },
            { "grey_anchor_scale", anchor },
            { "displayed_diffuse_white_nits", diffuseWhite.xyz[1] },
            { "displayed_grey_nits", shown[GreyPatch].xyz[1] },
            { "target_grey_nits", targets[GreyPatch].xyz[1] },
            { "delta_e_itp", toJson(summarize(itpAbs)) },
            { "delta_e_itp_grey_anchored", toJson(summarize(itpAnchored)) },
            { "delta_e_itp_grey_anchored_chromatic_1_18", toJson(summarize(itpAnchoredChromatic)) },
            { "delta_e_2000", toJson(summarize(de00Abs)) },
            { "delta_e_2000_grey_anchored", toJson(summarize(de00Anchored)) },
            { "delta_e_2000_grey_anchored_chromatic_1_18",
                toJson(summarize(de00AnchoredChromatic)) },
            { "cielab_hue_shift_abs_grey_anchored_chromatic", toJson(summarize(hueShift)) },
            { "delta_e_itp_luminance_matched", toJson(summarize(itpMatched)) },
            { "delta_e_2000_luminance_matched", toJson(summarize(de00Matched)) },
            { "patches", patches } };
    }

    // ------------------------------------------------------------ c. ramps

    // Reversal tolerances: any drop beyond floating noise, and a "significant" drop of
    // more than 0.5 Delta E ITP-equivalent (0.5/720 in I or chroma, 0.5 degree in hue).
    constexpr double SignificantItp = 0.5 / 720.0;
    constexpr double SignificantHueDegrees = 0.5;

    struct RampResult {
        size_t reversals = 0;
        size_t significantReversals = 0;
        double secondDifferenceEnergy = 0.0; // mean of |d2|^2, Delta E ITP units
        double secondDifferenceMax = 0.0;    // max |d2|, Delta E ITP units
        double secondDifferenceMaxAt = 0.0;  // ramp parameter (stops, degrees, saturation)
        double firstSignificantReversalAt = std::nan("");
    };

    // ITP-scaled vector for second differences: 720 * (I, Ct/2, Cp).
    Vec3 itpVector(const Displayed& d) {
        return { 720.0 * d.ictcp[0], 360.0 * d.ictcp[1], 720.0 * d.ictcp[2] };
    }

    void secondDifferences(const std::vector<Displayed>& ramp,
        const std::vector<double>& parameter, RampResult& result) {
        double sum = 0.0;
        size_t count = 0;
        for (size_t i = 1; i + 1 < ramp.size(); ++i) {
            const Vec3 a = itpVector(ramp[i - 1]), b = itpVector(ramp[i]),
                c = itpVector(ramp[i + 1]);
            const double d2 = std::sqrt(std::pow(a[0] - 2.0 * b[0] + c[0], 2.0) +
                std::pow(a[1] - 2.0 * b[1] + c[1], 2.0) +
                std::pow(a[2] - 2.0 * b[2] + c[2], 2.0));
            sum += d2 * d2;
            if (d2 > result.secondDifferenceMax) {
                result.secondDifferenceMax = d2;
                result.secondDifferenceMaxAt = parameter[i];
            }
            ++count;
        }
        result.secondDifferenceEnergy = count ? sum / static_cast<double>(count) : 0.0;
    }

    void countReversal(RampResult& result, double backward, double significant,
        double parameter) {
        if (backward > 1.0e-9) ++result.reversals;
        if (backward > significant) {
            if (result.significantReversals == 0) result.firstSignificantReversalAt = parameter;
            ++result.significantReversals;
        }
    }

    RampResult exposureRamp(const OperatorUnderTest& subject, const Vec3& base) {
        std::vector<Displayed> ramp;
        std::vector<double> stops;
        for (int i = 0; i <= 320; ++i) {
            stops.push_back(-8.0 + i / 16.0);
            ramp.push_back(subject.show(scaled(base, std::exp2(stops.back()))));
        }
        RampResult result;
        for (size_t i = 1; i < ramp.size(); ++i) {
            countReversal(result, ramp[i - 1].ictcp[0] - ramp[i].ictcp[0], SignificantItp,
                stops[i]);
        }
        secondDifferences(ramp, stops, result);
        return result;
    }

    RampResult hueRamp(const OperatorUnderTest& subject, double saturation, double stops) {
        std::vector<Displayed> ramp;
        std::vector<double> hues;
        for (int i = 0; i <= 1440; ++i) {
            hues.push_back(i * 0.25);
            ramp.push_back(subject.show(hueFamilyColor(hues.back(), saturation,
                MidGrey * std::exp2(stops))));
        }
        RampResult result;
        for (size_t i = 1; i < ramp.size(); ++i) {
            if (col::ictcpChroma(ramp[i - 1].ictcp) < HueValidAbsoluteChroma ||
                col::ictcpChroma(ramp[i].ictcp) < HueValidAbsoluteChroma) continue;
            const double step = col::hueDifferenceDegrees(
                col::ictcpHueDegrees(ramp[i - 1].ictcp), col::ictcpHueDegrees(ramp[i].ictcp));
            countReversal(result, -step, SignificantHueDegrees, hues[i]);
        }
        secondDifferences(ramp, hues, result);
        return result;
    }

    struct ChromaRampResult {
        RampResult ramp;
        double firstBoundaryContact = -1.0; // input saturation; -1 = never
        size_t boundarySamples = 0;
    };

    bool onChromaBoundary(const Displayed& d) {
        const double high = std::max({ d.limiting[0], d.limiting[1], d.limiting[2] });
        const double low = std::min({ d.limiting[0], d.limiting[1], d.limiting[2] });
        return high > 0.0 && low <= 1.0e-3 * high;
    }

    ChromaRampResult chromaRamp(const OperatorUnderTest& subject, double hue, double stops) {
        std::vector<Displayed> ramp;
        std::vector<double> saturation;
        for (int i = 0; i <= 256; ++i) {
            saturation.push_back(i / 256.0);
            ramp.push_back(subject.show(hueFamilyColor(hue, saturation.back(),
                MidGrey * std::exp2(stops))));
        }
        ChromaRampResult result;
        for (size_t i = 0; i < ramp.size(); ++i) {
            if (onChromaBoundary(ramp[i])) {
                ++result.boundarySamples;
                if (result.firstBoundaryContact < 0.0) {
                    result.firstBoundaryContact = saturation[i];
                }
            }
            if (i == 0) continue;
            countReversal(result.ramp, col::ictcpChroma(ramp[i - 1].ictcp) -
                col::ictcpChroma(ramp[i].ictcp), SignificantItp, saturation[i]);
        }
        secondDifferences(ramp, saturation, result.ramp);
        return result;
    }

    Json rampFamilyJson(const std::vector<RampResult>& results, const std::vector<std::string>& labels) {
        size_t reversals = 0, significant = 0;
        double energy = 0.0, worst = 0.0, worstAt = 0.0;
        std::string worstLabel;
        Json withSignificant = Json::array();
        for (size_t i = 0; i < results.size(); ++i) {
            reversals += results[i].reversals;
            significant += results[i].significantReversals;
            energy += results[i].secondDifferenceEnergy;
            if (results[i].secondDifferenceMax > worst) {
                worst = results[i].secondDifferenceMax;
                worstAt = results[i].secondDifferenceMaxAt;
                worstLabel = labels[i];
            }
            if (results[i].significantReversals > 0) {
                withSignificant.push_back(Json{ { "ramp", labels[i] },
                    { "significant_reversals", results[i].significantReversals },
                    { "first_at", results[i].firstSignificantReversalAt },
                    { "max_second_difference", results[i].secondDifferenceMax },
                    { "max_second_difference_at", results[i].secondDifferenceMaxAt } });
            }
        }
        return Json{ { "ramps", results.size() }, { "reversals", reversals },
            { "significant_reversals", significant },
            { "mean_second_difference_energy",
                results.empty() ? 0.0 : energy / static_cast<double>(results.size()) },
            { "max_second_difference", worst }, { "max_second_difference_ramp", worstLabel },
            { "max_second_difference_at", worstAt },
            { "ramps_with_significant_reversals", withSignificant } };
    }

    Json evaluateRamps(const OperatorUnderTest& subject, Json& headline, Json& gamutOut) {
        std::vector<RampResult> exposure;
        std::vector<std::string> exposureLabels;
        exposure.push_back(exposureRamp(subject, { MidGrey, MidGrey, MidGrey }));
        exposureLabels.push_back("neutral");
        for (const double saturation : { 0.5, 1.0 }) {
            for (int h = 0; h < HueCount; ++h) {
                const double hue = 360.0 * h / HueCount;
                exposure.push_back(exposureRamp(subject, hueFamilyColor(hue, saturation, MidGrey)));
                exposureLabels.push_back("hue " + fixed(hue, 0) + " sat " + fixed(saturation, 2));
            }
        }
        std::vector<RampResult> hue;
        std::vector<std::string> hueLabels;
        for (const double saturation : { 0.5, 1.0 }) {
            for (const double stops : { 0.0, 4.0 }) {
                hue.push_back(hueRamp(subject, saturation, stops));
                hueLabels.push_back("sat " + fixed(saturation, 2) + " at " + fixed(stops, 0) +
                    " stops");
            }
        }
        std::vector<RampResult> chroma;
        std::vector<std::string> chromaLabels;
        Json approach = Json::array();
        for (const double stops : { 0.0, 4.0 }) {
            for (int h = 0; h < HueCount; ++h) {
                const double hueDegrees = 360.0 * h / HueCount;
                const ChromaRampResult r = chromaRamp(subject, hueDegrees, stops);
                chroma.push_back(r.ramp);
                chromaLabels.push_back("hue " + fixed(hueDegrees, 0) + " at " + fixed(stops, 0) +
                    " stops");
                approach.push_back(Json{ { "hue_degrees", hueDegrees }, { "stops", stops },
                    { "first_boundary_contact_saturation", r.firstBoundaryContact },
                    { "boundary_fraction", static_cast<double>(r.boundarySamples) / 257.0 },
                    { "chroma_max_second_difference", r.ramp.secondDifferenceMax } });
            }
        }
        gamutOut["chroma_ramp_boundary_approach"] = approach;
        Json result{
            { "definition", "Exposure ramps: neutral + 24 hues x saturation 0.5/1.0, -8..+12 "
                "stops in 1/16-stop steps; reversal = drop in ICtCp I. Hue ramps: 0..360 "
                "degrees in 0.25-degree steps at saturation 0.5/1.0, 0 and +4 stops; "
                "reversal = backward ICtCp hue step (chroma >= 3/720). Chroma ramps: "
                "24 hues, saturation 0..1 in 1/256 steps, 0 and +4 stops; reversal = drop "
                "in ICtCp chroma. Significant = more than 0.5 Delta E ITP (0.5 degree for "
                "hue). Second difference = |x[i-1] - 2x[i] + x[i+1]| of 720*(I, Ct/2, Cp)." },
            { "exposure", rampFamilyJson(exposure, exposureLabels) },
            { "hue", rampFamilyJson(hue, hueLabels) },
            { "chroma", rampFamilyJson(chroma, chromaLabels) } };
        size_t significant = 0, any = 0;
        for (const char* family : { "exposure", "hue", "chroma" }) {
            significant += result[family]["significant_reversals"].get<size_t>();
            any += result[family]["reversals"].get<size_t>();
        }
        headline["ramp_reversals"] = any;
        headline["ramp_significant_reversals"] = significant;
        headline["exposure_ramp_max_second_difference"] =
            result["exposure"]["max_second_difference"];
        headline["hue_ramp_max_second_difference"] = result["hue"]["max_second_difference"];
        headline["chroma_ramp_max_second_difference"] = result["chroma"]["max_second_difference"];
        return result;
    }

    // ------------------------------------------------------------ d. neutral axis, gamut

    Json evaluateNeutralAndGamut(const OperatorUnderTest& subject, uint64_t seed,
        size_t gamutSamples, Json& headline, Json gamut) {
        // Neutral axis.
        std::vector<double> itpDeviation, labChroma;
        double peak = 0.0, stopsAt99 = -1.0;
        std::vector<std::pair<double, double>> curve;
        for (int i = 0; i <= 176; ++i) {
            const double stops = -10.0 + i / 8.0;
            const double v = MidGrey * std::exp2(stops);
            const Displayed d = subject.show({ v, v, v });
            itpDeviation.push_back(720.0 * std::hypot(0.5 * d.ictcp[1], d.ictcp[2]));
            labChroma.push_back(std::hypot(d.lab[1], d.lab[2]));
            curve.emplace_back(stops, d.xyz[1]);
            peak = std::max(peak, d.xyz[1]);
        }
        for (const auto& [stops, nits] : curve) {
            if (nits >= 0.99 * peak) {
                stopsAt99 = stops;
                break;
            }
        }
        Json tone = Json::array();
        for (const double stops : { -10.0, -8.0, -6.0, -4.0, -2.0, 0.0, 1.0, 2.0, 3.0, 4.0,
            6.0, 8.0, 10.0, 12.0 }) {
            for (const auto& [s, nits] : curve) {
                if (std::abs(s - stops) < 1.0e-9) tone.push_back(Json{ { "stops", s },
                    { "scene", MidGrey * std::exp2(s) }, { "nits", nits } });
            }
        }
        const Stats neutralItp = summarize(itpDeviation);
        const Stats neutralLab = summarize(labChroma);
        headline["neutral_max_delta_e_itp"] = neutralItp.max;
        headline["neutral_max_cielab_chroma"] = neutralLab.max;
        headline["peak_nits_reached"] = peak;

        // Gamut boundary over the hue-family sweeps and random AP1 colours.
        SplitMix64 rng{ seed ^ 0x6A0B0D7ull };
        size_t total = 0, onChroma = 0, onPeak = 0, outsideLimiting = 0;
        double worstOutside = 0.0;
        const double peakNits = subject.frame.display.peakNits;
        const auto classify = [&](const Displayed& d) {
            ++total;
            const double high = std::max({ d.limiting[0], d.limiting[1], d.limiting[2] });
            const double low = std::min({ d.limiting[0], d.limiting[1], d.limiting[2] });
            if (high > 0.0 && low < -1.0e-4 * high) {
                ++outsideLimiting;
                worstOutside = std::max(worstOutside, -low / high);
            }
            else if (high > 0.0 && low <= 1.0e-3 * high) ++onChroma;
            if (high >= peakNits * (1.0 - 1.0e-3)) ++onPeak;
        };
        for (const double saturation : SaturationLevels) {
            for (int h = 0; h < HueCount; ++h) {
                const Vec3 base = hueFamilyColor(360.0 * h / HueCount, saturation, MidGrey);
                for (double s = SweepMinStops; s <= SweepMaxStops + 1.0e-9; s += SweepStep) {
                    classify(subject.show(scaled(base, std::exp2(s))));
                }
            }
        }
        for (size_t i = 0; i < gamutSamples; ++i) {
            Vec3 rgb{ rng.uniform(), rng.uniform(), rng.uniform() };
            const double y = sceneFrame().luminance(rgb);
            if (y <= 1.0e-6) continue;
            rgb = scaled(rgb, MidGrey * std::exp2(-6.0 + 16.0 * rng.uniform()) / y);
            const double high = std::max({ rgb[0], rgb[1], rgb[2] });
            if (high > 60000.0) rgb = scaled(rgb, 60000.0 / high);
            classify(subject.show(rgb));
        }
        const double denominator = std::max<double>(1.0, static_cast<double>(total));
        headline["gamut_fraction_outside_limiting"] = outsideLimiting / denominator;
        headline["gamut_fraction_on_chroma_boundary"] = onChroma / denominator;
        gamut["definition"] = "Samples: the hue-drift sweeps plus random AP1 colours "
            "(luminance 0.18 x 2^U(-6,10), max channel <= 60000). In limiting-primaries "
            "linear RGB: outside = min < -1e-4 max; on chroma boundary = |min| <= 1e-3 max; "
            "on peak = max >= 0.999 peak. Chroma-ramp approach: input saturation at which "
            "the displayed colour first touches the chroma boundary (-1 = never).";
        gamut["samples"] = total;
        gamut["fraction_outside_limiting"] = outsideLimiting / denominator;
        gamut["worst_outside_ratio"] = worstOutside;
        gamut["fraction_on_chroma_boundary"] = onChroma / denominator;
        gamut["fraction_at_peak"] = onPeak / denominator;
        return Json{
            { "neutral_axis", Json{
                { "definition", "Greys -10..+12 stops around 0.18 in 1/8-stop steps. "
                    "Deviation = 720*sqrt((Ct/2)^2 + Cp^2) (Delta E ITP from the neutral "
                    "of equal I) and CIELAB C*ab against D65 x reference white." },
                { "delta_e_itp_from_neutral", toJson(neutralItp) },
                { "cielab_chroma", toJson(neutralLab) },
                { "peak_nits_reached", peak },
                { "stops_to_99_percent_of_peak", stopsAt99 },
                { "tone_scale", tone } } },
            { "gamut", gamut } };
    }

    // ------------------------------------------------------------ e. HDR/SDR agreement

    Json evaluateAgreement(const OperatorUnderTest& hdr, const OperatorUnderTest& sdr) {
        struct Sample { Vec3 scene; double luminance; };
        std::vector<Sample> samples;
        double exposure = 0.0;
        for (const ChartSample& c : chartSamples(&exposure)) {
            samples.push_back({ c.sceneAcesCg, sceneFrame().luminance(c.sceneAcesCg) });
        }
        for (const double saturation : SaturationLevels) {
            for (int h = 0; h < HueCount; ++h) {
                const Vec3 base = hueFamilyColor(360.0 * h / HueCount, saturation, MidGrey);
                for (int s = -4; s <= 4; ++s) {
                    samples.push_back({ scaled(base, std::exp2(s)), MidGrey * std::exp2(s) });
                }
            }
        }
        for (int i = 0; i <= 28; ++i) {
            const double v = MidGrey * std::exp2(-8.0 + 0.5 * i);
            samples.push_back({ { v, v, v }, v });
        }
        const double frameWhite = hdr.frame.display.referenceWhiteNits;
        const double greyHdr = hdr.show({ MidGrey, MidGrey, MidGrey }).xyz[1];
        const double greySdr = sdr.show({ MidGrey, MidGrey, MidGrey }).xyz[1];
        struct Band { const char* name; double low; double high; std::vector<double> ref, grey; };
        std::array<Band, 4> bands{ { { "shadows (Y < 0.05)", 0.0, 0.05, {}, {} },
            { "midtones (0.05 <= Y < 0.5)", 0.05, 0.5, {}, {} },
            { "upper diffuse (0.5 <= Y < 2)", 0.5, 2.0, {}, {} },
            { "highlights (Y >= 2)", 2.0, 1.0e30, {}, {} } } };
        std::vector<double> allRef, allGrey;
        for (const Sample& sample : samples) {
            const Displayed h = hdr.show(sample.scene);
            const Displayed s = sdr.show(sample.scene);
            // Reference-white normalisation, expressed at the HDR reference white.
            const Vec3 hRef = col::rec2020NitsToIctcp(col::multiply(hdr.frame.xyzToRec2020,
                scaled(h.xyz, frameWhite / hdr.frame.display.referenceWhiteNits)));
            const Vec3 sRef = col::rec2020NitsToIctcp(col::multiply(hdr.frame.xyzToRec2020,
                scaled(s.xyz, frameWhite / sdr.frame.display.referenceWhiteNits)));
            // Mid-grey normalisation: SDR scaled so its 0.18 grey matches the HDR grey.
            const Vec3 sGrey = col::rec2020NitsToIctcp(col::multiply(hdr.frame.xyzToRec2020,
                scaled(s.xyz, greyHdr / greySdr)));
            const double dRef = col::deltaEItp(hRef, sRef);
            const double dGrey = col::deltaEItp(h.ictcp, sGrey);
            allRef.push_back(dRef);
            allGrey.push_back(dGrey);
            for (Band& band : bands) {
                if (sample.luminance >= band.low && sample.luminance < band.high) {
                    band.ref.push_back(dRef);
                    band.grey.push_back(dGrey);
                }
            }
        }
        Json bandJson = Json::array();
        for (const Band& band : bands) {
            bandJson.push_back(Json{ { "band", band.name },
                { "reference_white_normalised", toJson(summarize(band.ref)) },
                { "mid_grey_normalised", toJson(summarize(band.grey)) } });
        }
        return Json{ { "hdr", hdr.op.name }, { "sdr", sdr.op.name },
            { "definition", "Samples: chart patches, hue families at -4..+4 stops, and "
                "neutrals -8..+6 stops; bands by scene luminance. Reference-white "
                "normalisation: each rendering divided by its reference white (HDR "
                "203, SDR 100 nits) and expressed at the HDR reference white (203 nits) "
                "before ICtCp. Mid-grey normalisation: the SDR rendering scaled so its "
                "displayed 0.18 grey equals the HDR rendering's; compared in absolute "
                "HDR nits. Delta E ITP." },
            { "hdr_grey_nits", greyHdr }, { "sdr_grey_nits", greySdr },
            { "reference_white_normalised", toJson(summarize(allRef)) },
            { "mid_grey_normalised", toJson(summarize(allGrey)) },
            { "bands", bandJson } };
    }

    // ------------------------------------------------------------ f. LUT comparison

    constexpr double ShaperMinLog2 = -10.0;
    constexpr double ShaperMaxLog2 = 16.0;

    struct SampleSet {
        std::string name;
        std::string definition;
        std::vector<Vec3> inputs;
    };

    SampleSet denseRandomSet(uint64_t seed, size_t count) {
        SampleSet set{ "dense-random", "uniform in log2-shaper space [2^-10, 2^16] per "
            "channel (the bake's validation distribution)", {} };
        SplitMix64 rng{ seed ^ 0xD3A5Eull };
        for (size_t i = 0; i < count; ++i) {
            set.inputs.push_back({ ev::lutShaperInverse(rng.uniform(), ShaperMinLog2, ShaperMaxLog2),
                ev::lutShaperInverse(rng.uniform(), ShaperMinLog2, ShaperMaxLog2),
                ev::lutShaperInverse(rng.uniform(), ShaperMinLog2, ShaperMaxLog2) });
        }
        return set;
    }

    SampleSet gamutEdgeSet(uint64_t seed, size_t count) {
        SampleSet set{ "gamut-edge", "shaper-space random with one channel (and with "
            "probability 0.5 a second) within the first three LUT cells of zero: the AP1 "
            "gamut faces where M1.6c saw the large interpolation errors", {} };
        SplitMix64 rng{ seed ^ 0xED6Eull };
        constexpr double EdgeCells = 3.0 / 127.0;
        for (size_t i = 0; i < count; ++i) {
            std::array<double, 3> u{ rng.uniform(), rng.uniform(), rng.uniform() };
            const size_t first = static_cast<size_t>(rng.next() % 3u);
            u[first] = EdgeCells * rng.uniform();
            if (rng.uniform() < 0.5) u[(first + 1u + rng.next() % 2u) % 3u] = EdgeCells * rng.uniform();
            set.inputs.push_back({ ev::lutShaperInverse(u[0], ShaperMinLog2, ShaperMaxLog2),
                ev::lutShaperInverse(u[1], ShaperMinLog2, ShaperMaxLog2),
                ev::lutShaperInverse(u[2], ShaperMinLog2, ShaperMaxLog2) });
        }
        return set;
    }

    SampleSet nodeSet(const col::AcesOutputLut& lut, uint32_t stride) {
        SampleSet set{ "lut-nodes", "LUT node inputs (every " + std::to_string(stride) +
            "th node per axis plus the last)", {} };
        std::vector<uint32_t> indices;
        for (uint32_t i = 0; i < lut.size; i += stride) indices.push_back(i);
        if (indices.back() != lut.size - 1u) indices.push_back(lut.size - 1u);
        for (const uint32_t g : indices) {
            for (const uint32_t b : indices) {
                for (const uint32_t r : indices) {
                    set.inputs.push_back({ ev::lutNodeInput(lut, r), ev::lutNodeInput(lut, g),
                        ev::lutNodeInput(lut, b) });
                }
            }
        }
        return set;
    }

    // Tail of an error distribution: p99.9 and the fractions above the visibility
    // threshold (1) and 2.
    Json tailJson(std::vector<double> values) {
        if (values.empty()) return Json::object();
        std::sort(values.begin(), values.end());
        const double n = static_cast<double>(values.size());
        const auto over = [&](double threshold) {
            return static_cast<double>(values.end() - std::upper_bound(values.begin(),
                values.end(), threshold)) / n;
        };
        return Json{ { "p99_9", values[static_cast<size_t>(0.999 * (n - 1.0))] },
            { "fraction_over_1", over(1.0) }, { "fraction_over_2", over(2.0) } };
    }

    Json compareOperators(const OperatorUnderTest& a, const OperatorUnderTest& b,
        const SampleSet& set) {
        std::vector<double> encodedError, itp, de00;
        encodedError.reserve(set.inputs.size() * 3u);
        itp.reserve(set.inputs.size());
        const bool hdr = a.frame.display.isHdr();
        double worst = -1.0;
        Vec3 worstInput{};
        for (const Vec3& input : set.inputs) {
            const Vec3 ea = a.op.evaluateEncoded(input);
            const Vec3 eb = b.op.evaluateEncoded(input);
            for (size_t c = 0; c < 3; ++c) {
                const double e = std::abs(ea[c] - eb[c]);
                encodedError.push_back(e);
                if (e > worst) {
                    worst = e;
                    worstInput = input;
                }
            }
            const Displayed da = a.frame.fromNits(ev::decodeDisplay(a.frame.display, ea));
            const Displayed db = b.frame.fromNits(ev::decodeDisplay(b.frame.display, eb));
            itp.push_back(col::deltaEItp(da.ictcp, db.ictcp));
            if (!hdr) de00.push_back(col::deltaE2000(da.lab, db.lab));
        }
        Json out{ { "a", a.op.name }, { "b", b.op.name }, { "set", set.name },
            { "set_definition", set.definition }, { "samples", set.inputs.size() },
            { "encoded_absolute_error", toJson(summarize(encodedError)) },
            { "encoded_absolute_error_tail", tailJson(encodedError) },
            { "delta_e_itp", toJson(summarize(itp)) },
            { "delta_e_itp_tail", tailJson(itp) } };
        if (!hdr) {
            out["delta_e_2000"] = toJson(summarize(de00));
            out["delta_e_2000_tail"] = tailJson(de00);
        }
        out["worst_encoded_input_acescg"] = toJson(worstInput);
        return out;
    }

    // Node-level audit of a baked LUT: range, and nodes that disagree with the mean of
    // their six axis neighbours (edge-clamped). A deviation near 1.0 in a smooth region
    // is a defective node (for example an evaluator failure baked as black).
    Json auditLutNodes(const col::AcesOutputLut& lut, const std::string& name) {
        const int64_t n = lut.size;
        const uint32_t columns = lut.tileColumns();
        const auto at = [&](int64_t r, int64_t g, int64_t b, size_t c) {
            const auto clampIndex = [n](int64_t i) {
                return static_cast<uint32_t>(std::clamp<int64_t>(i, 0, n - 1));
            };
            return static_cast<double>(lut.rgba32f[col::AcesOutputLut::texelIndex(
                lut.size, columns, clampIndex(r), clampIndex(g), clampIndex(b)) * 4u + c]);
        };
        double minimum = 1.0e30, maximum = -1.0e30;
        size_t below = 0, above = 0, over002 = 0, over01 = 0, over05 = 0;
        Json defective = Json::array();
        for (int64_t g = 0; g < n; ++g) {
            for (int64_t b = 0; b < n; ++b) {
                for (int64_t r = 0; r < n; ++r) {
                    double deviation = 0.0;
                    Vec3 value{}, neighbours{};
                    for (size_t c = 0; c < 3; ++c) {
                        value[c] = at(r, g, b, c);
                        minimum = std::min(minimum, value[c]);
                        maximum = std::max(maximum, value[c]);
                        neighbours[c] = (at(r - 1, g, b, c) + at(r + 1, g, b, c) +
                            at(r, g - 1, b, c) + at(r, g + 1, b, c) +
                            at(r, g, b - 1, c) + at(r, g, b + 1, c)) / 6.0;
                        deviation = std::max(deviation, std::abs(value[c] - neighbours[c]));
                    }
                    if (std::min({ value[0], value[1], value[2] }) < -1.0e-6) ++below;
                    if (std::max({ value[0], value[1], value[2] }) > 1.0 + 1.0e-4) ++above;
                    if (deviation > 0.02) ++over002;
                    if (deviation > 0.1) ++over01;
                    if (deviation > 0.5) {
                        ++over05;
                        if (defective.size() < 32) {
                            defective.push_back(Json{
                                { "node_rgb", { r, g, b } },
                                { "input_acescg", toJson(Vec3{ ev::lutNodeInput(lut, static_cast<uint32_t>(r)),
                                    ev::lutNodeInput(lut, static_cast<uint32_t>(g)),
                                    ev::lutNodeInput(lut, static_cast<uint32_t>(b)) }) },
                                { "value", toJson(value) }, { "neighbour_mean", toJson(neighbours) },
                                { "deviation", deviation } });
                        }
                    }
                }
            }
        }
        return Json{ { "operator", name }, { "size", n },
            { "encoded_min", minimum }, { "encoded_max", maximum },
            { "nodes_below_zero", below }, { "nodes_above_one", above },
            { "nodes_deviation_over_0_02", over002 }, { "nodes_deviation_over_0_1", over01 },
            { "defective_nodes_deviation_over_0_5", over05 }, { "defective_nodes", defective } };
    }

    // ------------------------------------------------------------ markdown

    std::string markdownSummary(const Json& report) {
        std::ostringstream md;
        md << "# IridiumColorEval summary\n\n"
           << "Schema `" << report["schema"].get<std::string>() << "`, seed `"
           << report["config"]["seed"].get<uint64_t>() << "`. HDR reference condition "
              "first; SDR is the derived check (ADR-0018 decision 1).\n\n";
        md << "## Headline per operator\n\n"
           << "| Operator | Display | Chart metric | Chart mean / max | Chart grey-anchored "
              "mean / max | Chart luminance-matched mean / max | Hue drift max (ICtCp deg, "
              "sat 0.5 / 1.0) | Hue drift max (JMh deg, sat 0.5 / 1.0) | Neutral max dE ITP "
              "| Ramp reversals (significant) | Outside limiting gamut |\n"
           << "|---|---|---|---|---|---|---|---|---|---|---|\n";
        for (const Json& op : report["operators"]) {
            const Json& h = op["headline"];
            md << "| " << op["name"].get<std::string>() << " | "
               << op["display"]["name"].get<std::string>() << " | "
               << h["chart_metric"].get<std::string>() << " | "
               << fixed(h["chart_mean"].get<double>(), 2) << " / "
               << fixed(h["chart_max"].get<double>(), 2) << " | "
               << fixed(h["chart_grey_anchored_mean"].get<double>(), 2) << " / "
               << fixed(h["chart_grey_anchored_max"].get<double>(), 2) << " | "
               << fixed(h["chart_luminance_matched_mean"].get<double>(), 2) << " / "
               << fixed(h["chart_luminance_matched_max"].get<double>(), 2) << " | "
               << fixed(h["hue_drift_max_sat_0_5"].get<double>(), 1) << " / "
               << fixed(h["hue_drift_max_sat_1_0"].get<double>(), 1) << " | "
               << fixed(h["hue_drift_jmh_max_sat_0_5"].get<double>(), 1) << " / "
               << fixed(h["hue_drift_jmh_max_sat_1_0"].get<double>(), 1) << " | "
               << fixed(h["neutral_max_delta_e_itp"].get<double>(), 3) << " | "
               << h["ramp_reversals"].get<size_t>() << " ("
               << h["ramp_significant_reversals"].get<size_t>() << ") | "
               << fixed(100.0 * h["gamut_fraction_outside_limiting"].get<double>(), 2)
               << "% |\n";
        }
        for (const Json& op : report["operators"]) {
            const Json& r = op["results"];
            md << "\n## " << op["name"].get<std::string>() << "\n\n";
            const Json& chart = r["chart"];
            md << "Chart: exposure " << fixed(chart["exposure"].get<double>(), 4)
               << "; displayed grey " << fixed(chart["displayed_grey_nits"].get<double>(), 2)
               << " nits (target " << fixed(chart["target_grey_nits"].get<double>(), 2)
               << "); 100% diffuse white displays at "
               << fixed(chart["displayed_diffuse_white_nits"].get<double>(), 1)
               << " nits (reference white " << fixed(chart["reference_white_nits"].get<double>(), 0)
               << ").\n\n"
               << "| Patch | Target nits | Displayed nits | dE ITP | dE ITP anchored | "
                  "dE2000 | dE2000 anchored | dE ITP lum-matched | dE2000 lum-matched |\n"
                  "|---|---|---|---|---|---|---|---|---|\n";
            for (const Json& p : chart["patches"]) {
                md << "| " << p["index"].get<int>() << " " << p["name"].get<std::string>()
                   << " | " << fixed(p["target_luminance_nits"].get<double>(), 2)
                   << " | " << fixed(p["displayed_luminance_nits"].get<double>(), 2)
                   << " | " << fixed(p["delta_e_itp"].get<double>(), 2)
                   << " | " << fixed(p["delta_e_itp_grey_anchored"].get<double>(), 2)
                   << " | " << fixed(p["delta_e_2000"].get<double>(), 2)
                   << " | " << fixed(p["delta_e_2000_grey_anchored"].get<double>(), 2)
                   << " | " << fixed(p["delta_e_itp_luminance_matched"].get<double>(), 2)
                   << " | " << fixed(p["delta_e_2000_luminance_matched"].get<double>(), 2) << " |\n";
            }
            md << "\nHue drift (degrees, max over 24 hues; core = -4..+3 stops):\n\n"
               << "| Saturation | ICtCp max | ICtCp core max | ICtCp mean of max | worst hue "
                  "| CIELAB max | OKLab max | JMh max | JMh mean of max | OKLab render offset max "
                  "| JMh render offset max |\n"
               << "|---|---|---|---|---|---|---|---|---|---|---|\n";
            for (const Json& s : r["hue_drift"]["summary"]) {
                md << "| " << fixed(s["saturation"].get<double>(), 2)
                   << " | " << fixed(s["ictcp_max_over_hues"].get<double>(), 1)
                   << " | " << fixed(s["ictcp_core_max_over_hues"].get<double>(), 1)
                   << " | " << fixed(s["ictcp_mean_of_per_hue_max"].get<double>(), 1)
                   << " | " << fixed(s["ictcp_worst_hue_degrees"].get<double>(), 0)
                   << " | " << fixed(s["cielab_max_over_hues"].get<double>(), 1)
                   << " | " << fixed(s["oklab_max_over_hues"].get<double>(), 1)
                   << " | " << fixed(s["jmh_max_over_hues"].get<double>(), 1)
                   << " | " << fixed(s["jmh_mean_of_per_hue_max"].get<double>(), 1)
                   << " | " << fixed(s["oklab_render_hue_offset_abs_max"].get<double>(), 1)
                   << " | " << fixed(s["jmh_render_hue_offset_abs_max"].get<double>(), 2)
                   << " |\n";
            }
            md << "\nRamps (worst ramp @ parameter: stops, degrees or saturation):\n\n"
                  "| Family | Ramps | Reversals | Significant | Mean d2 energy "
                  "| Max d2 | Worst ramp |\n|---|---|---|---|---|---|---|\n";
            for (const char* family : { "exposure", "hue", "chroma" }) {
                const Json& f = r["ramps"][family];
                md << "| " << family << " | " << f["ramps"].get<size_t>() << " | "
                   << f["reversals"].get<size_t>() << " | "
                   << f["significant_reversals"].get<size_t>() << " | "
                   << fixed(f["mean_second_difference_energy"].get<double>(), 4) << " | "
                   << fixed(f["max_second_difference"].get<double>(), 3) << " | "
                   << f["max_second_difference_ramp"].get<std::string>() << " @ "
                   << fixed(f["max_second_difference_at"].get<double>(), 3) << " |\n";
            }
            for (const char* family : { "exposure", "hue", "chroma" }) {
                for (const Json& s : r["ramps"][family]["ramps_with_significant_reversals"]) {
                    md << "\n- " << family << " ramp `" << s["ramp"].get<std::string>()
                       << "`: " << s["significant_reversals"].get<size_t>()
                       << " significant reversal(s), first at "
                       << fixed(s["first_at"].get<double>(), 3) << "; max d2 "
                       << fixed(s["max_second_difference"].get<double>(), 2) << " at "
                       << fixed(s["max_second_difference_at"].get<double>(), 3) << ".";
                }
            }
            md << "\n";
            const Json& n = r["neutral_and_gamut"]["neutral_axis"];
            const Json& g = r["neutral_and_gamut"]["gamut"];
            md << "\nNeutral axis: max dE ITP from neutral "
               << fixed(n["delta_e_itp_from_neutral"]["max"].get<double>(), 4)
               << ", max C*ab " << fixed(n["cielab_chroma"]["max"].get<double>(), 4)
               << "; peak reached " << fixed(n["peak_nits_reached"].get<double>(), 1)
               << " nits, 99% of peak at " << fixed(n["stops_to_99_percent_of_peak"].get<double>(), 2)
               << " stops above 0.18.\n\nGamut (" << g["samples"].get<size_t>()
               << " samples): outside limiting "
               << fixed(100.0 * g["fraction_outside_limiting"].get<double>(), 3)
               << "% (worst ratio " << fixed(g["worst_outside_ratio"].get<double>(), 4)
               << "), on chroma boundary "
               << fixed(100.0 * g["fraction_on_chroma_boundary"].get<double>(), 2)
               << "%, at peak " << fixed(100.0 * g["fraction_at_peak"].get<double>(), 2) << "%.\n";
        }
        if (!report["hdr_sdr_agreement"].empty()) {
            md << "\n## HDR/SDR agreement (dE ITP)\n\n| Pair | Band | Ref-white norm. mean / "
                  "p95 / max | Mid-grey norm. mean / p95 / max |\n|---|---|---|---|\n";
            for (const Json& pair : report["hdr_sdr_agreement"]) {
                const std::string name = pair["hdr"].get<std::string>() + " vs " +
                    pair["sdr"].get<std::string>();
                const auto row = [&](const std::string& band, const Json& a, const Json& b) {
                    md << "| " << name << " | " << band << " | "
                       << fixed(a["mean"].get<double>(), 2) << " / "
                       << fixed(a["p95"].get<double>(), 2) << " / "
                       << fixed(a["max"].get<double>(), 2) << " | "
                       << fixed(b["mean"].get<double>(), 2) << " / "
                       << fixed(b["p95"].get<double>(), 2) << " / "
                       << fixed(b["max"].get<double>(), 2) << " |\n";
                };
                row("all", pair["reference_white_normalised"], pair["mid_grey_normalised"]);
                for (const Json& band : pair["bands"]) {
                    row(band["band"].get<std::string>(), band["reference_white_normalised"],
                        band["mid_grey_normalised"]);
                }
            }
        }
        md << "\n## LUT interpolation\n\n| A | B | Set | Samples | Encoded max / p99.9 / p99 / mean "
              "| dE ITP max / p99.9 / p99 / mean | dE ITP > 1 | dE2000 max / p99.9 / p99 (SDR) "
              "| dE2000 > 1 |\n|---|---|---|---|---|---|---|---|---|\n";
        for (const Json& c : report["lut_interpolation"]["comparisons"]) {
            const Json& e = c["encoded_absolute_error"];
            const Json& et = c["encoded_absolute_error_tail"];
            const Json& d = c["delta_e_itp"];
            const Json& dt = c["delta_e_itp_tail"];
            md << "| " << c["a"].get<std::string>() << " | " << c["b"].get<std::string>()
               << " | " << c["set"].get<std::string>() << " | " << c["samples"].get<size_t>()
               << " | " << std::scientific << std::setprecision(2) << e["max"].get<double>()
               << " / " << et["p99_9"].get<double>() << " / " << e["p99"].get<double>()
               << " / " << e["mean"].get<double>()
               << " | " << d["max"].get<double>() << " / " << dt["p99_9"].get<double>()
               << " / " << d["p99"].get<double>() << " / " << d["mean"].get<double>()
               << " | " << dt["fraction_over_1"].get<double>() << " | ";
            if (c.contains("delta_e_2000")) {
                md << c["delta_e_2000"]["max"].get<double>() << " / "
                   << c["delta_e_2000_tail"]["p99_9"].get<double>() << " / "
                   << c["delta_e_2000"]["p99"].get<double>() << " | "
                   << c["delta_e_2000_tail"]["fraction_over_1"].get<double>();
            }
            else {
                md << "- | -";
            }
            md << std::defaultfloat << " |\n";
        }
        md << "\n" << report["lut_interpolation"]["status"].get<std::string>() << "\n";
        md << "\nNode audit:\n\n| LUT | Encoded min / max | Nodes < 0 | Nodes > 1 | Dev > 0.02 "
              "| Dev > 0.1 | Defective (> 0.5) |\n|---|---|---|---|---|---|---|\n";
        for (const Json& a : report["lut_interpolation"]["node_audit"]) {
            md << "| " << a["operator"].get<std::string>() << " | "
               << fixed(a["encoded_min"].get<double>(), 4) << " / "
               << fixed(a["encoded_max"].get<double>(), 4) << " | "
               << a["nodes_below_zero"].get<size_t>() << " | "
               << a["nodes_above_one"].get<size_t>() << " | "
               << a["nodes_deviation_over_0_02"].get<size_t>() << " | "
               << a["nodes_deviation_over_0_1"].get<size_t>() << " | "
               << a["defective_nodes_deviation_over_0_5"].get<size_t>() << " |\n";
        }
        for (const Json& a : report["lut_interpolation"]["node_audit"]) {
            for (const Json& d : a["defective_nodes"]) {
                md << "\n- Defective node in " << a["operator"].get<std::string>()
                   << ": node (r,g,b) " << d["node_rgb"].dump() << ", input ACEScg "
                   << d["input_acescg"].dump() << ", value " << d["value"].dump()
                   << ", neighbour mean " << d["neighbour_mean"].dump() << ".";
            }
        }
        md << "\n";
        for (const Json& s : report["lut_interpolation"]["bake_sidecar_validation"]) {
            md << "\n- Bake sidecar (OCIO direct vs LUT, " << s["operator"].get<std::string>()
               << "): max " << s["encoded_absolute_error_max"].dump() << ", p99 "
               << s["encoded_absolute_error_p99"].dump() << ", mean "
               << s["encoded_absolute_error_mean"].dump() << " over "
               << s["random_rgb_samples"].dump() << " samples.";
        }
        md << "\n";
        if (report.contains("lut_precision")) md << ev::lutPrecisionMarkdown(report["lut_precision"]);
        return md.str();
    }

    // ------------------------------------------------------------ main

    struct Options {
        std::optional<fs::path> outDir;
        fs::path hdrLut = ProjectRoot / "assets/color/aces2_p3d65_1000nit_rec2100_pq_128.irlt";
        fs::path sdrLut = ProjectRoot / "assets/color/aces2_rec709_100nit_srgb_128.irlt";
        uint64_t seed = DefaultSeed;
        size_t randomSamples = 100000;
        size_t gamutSamples = 20000;
        uint32_t nodeStride = 2;
        fs::path manifest = ProjectRoot / "assets/benchmarks/m9c/color-manifest.v1.json";
        size_t precisionSamples = 200000;
        unsigned threads = 0;
        bool noPrecision = false;
        bool force = false;
    };

    Options parse(int argc, char** argv) {
        Options options;
        for (int i = 1; i < argc; ++i) {
            const std::string_view option = argv[i];
            const auto value = [&]() -> std::string {
                if (i + 1 >= argc) throw std::runtime_error("missing value for " + std::string(option));
                return argv[++i];
            };
            if (option == "--out-dir") options.outDir = fs::path(value());
            else if (option == "--hdr-lut") options.hdrLut = value();
            else if (option == "--sdr-lut") options.sdrLut = value();
            else if (option == "--seed") options.seed = std::stoull(value(), nullptr, 0);
            else if (option == "--random-samples") options.randomSamples = std::stoull(value());
            else if (option == "--gamut-samples") options.gamutSamples = std::stoull(value());
            else if (option == "--node-stride") {
                options.nodeStride = static_cast<uint32_t>(std::max(1ull, std::stoull(value())));
            }
            else if (option == "--manifest") options.manifest = value();
            else if (option == "--precision-samples") options.precisionSamples = std::stoull(value());
            else if (option == "--threads") options.threads = static_cast<unsigned>(std::stoul(value()));
            else if (option == "--no-precision") options.noPrecision = true;
            else if (option == "--force") options.force = true;
            else if (option == "--help" || option == "-h") {
                printUsage(std::cout);
                std::exit(0);
            }
            else throw std::runtime_error("unknown option " + std::string(option));
        }
        if (!options.outDir) throw std::runtime_error("--out-dir is required");
        return options;
    }

    Json sidecarValidation(const fs::path& lutPath) {
        fs::path sidecar = lutPath;
        sidecar.replace_extension(".json");
        std::ifstream input(sidecar);
        if (!input) return Json{ { "sidecar", "missing" } };
        const Json data = Json::parse(input);
        Json out{ { "sidecar", sidecar.filename().generic_string() } };
        if (data.contains("asset")) out["sha256"] = data["asset"].value("sha256", "");
        if (data.contains("source")) {
            out["transform_id"] = data["source"].value("transform_id", "");
            out["aces_package"] = data["source"].value("aces_package", "");
        }
        if (data.contains("validation")) {
            const Json& v = data["validation"];
            for (const char* key : { "seed", "random_rgb_samples", "encoded_absolute_error_max",
                "encoded_absolute_error_p99", "encoded_absolute_error_mean" }) {
                if (v.contains(key)) out[key] = v[key];
            }
        }
        return out;
    }

    Json displayJson(const ev::DisplayCondition& d) {
        return Json{ { "name", d.name }, { "peak_nits", d.peakNits },
            { "reference_white_nits", d.referenceWhiteNits },
            { "limiting_primaries", toJson(d.limitingPrimaries) },
            { "encoding_primaries", toJson(d.encodingPrimaries) },
            { "transfer", ev::transferName(d.transfer) },
            { "relative_unit_nits", d.relativeUnitNits } };
    }

    int run(const Options& options) {
        fs::create_directories(*options.outDir);
        const fs::path reportPath = *options.outDir / "report.json";
        const fs::path summaryPath = *options.outDir / "summary.md";
        if (!options.force && (fs::exists(reportPath) || fs::exists(summaryPath))) {
            throw std::runtime_error("report exists in " + options.outDir->generic_string() +
                " (use --force)");
        }

        const auto hdrLut = std::make_shared<const col::AcesOutputLut>(
            col::loadAcesOutputLut(options.hdrLut));
        const auto sdrLut = std::make_shared<const col::AcesOutputLut>(
            col::loadAcesOutputLut(options.sdrLut));

        // The engine ACES 2 (C3): at the HDR reference (1000 nits), at the owner's
        // display in its HDR 400 True Black mode (460 nits) and at SDR 100. Each is
        // evaluated directly and through its generated 128^3 LUT, baked exactly as
        // OutputLutService bakes (LutPrecision.h).
        struct EngineSubject {
            ev::EngineAces2Config config;
            ev::DisplayCondition display;
            std::shared_ptr<const col::Aces2OutputTransform> transform;
            std::shared_ptr<const col::AcesOutputLut> lut;
        };
        std::vector<EngineSubject> engine;
        for (const auto& [config, display] : std::vector<std::pair<ev::EngineAces2Config,
            ev::DisplayCondition>>{ { ev::engineHdrConfig(1000.0f), ev::hdrReferenceCondition() },
                { ev::engineHdrConfig(460.0f), ev::hdrCondition(460.0) },
                { ev::engineSdrConfig(), ev::sdrReferenceCondition() } }) {
            auto transform = std::make_shared<const col::Aces2OutputTransform>(config.parameters);
            std::cerr << "baking engine LUT " << config.key << '\n';
            auto lut = std::make_shared<const col::AcesOutputLut>(ev::bakeEngineLut(*transform,
                config.encoding, ev::LutShape{}, options.threads));
            engine.push_back({ config, display, std::move(transform), std::move(lut) });
        }

        // HDR reference first (ADR-0018 decision 1), then 460 nits, then SDR.
        std::vector<OperatorUnderTest> subjects;
        const auto add = [&](ev::EvalOperator op, Json source, std::string family) {
            DisplayFrame frame(op.display);
            subjects.push_back({ std::move(op), std::move(frame), std::move(source),
                std::move(family) });
        };
        const auto addEngine = [&](const EngineSubject& e) {
            const Json parameters{ { "peak_nits", e.config.parameters.peakLuminanceNits },
                { "limiting", e.config.hdr ? "p3-d65" : "rec709" },
                { "encoding", e.config.hdr ? "rec2020 st2084-pq" : "rec709 srgb-piecewise" } };
            add(ev::makeEngineAces2Operator("engine-aces2-direct-" + e.config.key,
                "engine ACES 2 (Aces2OutputTransform::evaluate), evaluated directly",
                e.transform, e.config.encoding, e.display),
                Json{ { "evaluation", "direct" }, { "parameters", parameters } }, "engine-direct");
            add(ev::makeLutOperator("engine-aces2-lut128-" + e.config.key,
                "engine ACES 2 baked as OutputLutService bakes (128^3, log2 shaper "
                "[2^-10, 2^16]), CPU tetrahedral sampler", e.lut, e.display),
                Json{ { "evaluation", "generated 128^3 LUT" }, { "parameters", parameters } },
                "engine-lut128");
        };
        addEngine(engine[0]);
        add(ev::makeLutOperator("aces2-pinned-lut-hdr1000",
            "pinned ACES 2 LUT (OCIO 2.4.2 bake), CPU tetrahedral sampler",
            hdrLut, ev::hdrReferenceCondition()),
            Json{ { "lut", options.hdrLut.filename().generic_string() },
                { "bake", sidecarValidation(options.hdrLut) } }, "pinned");
        addEngine(engine[1]);
        addEngine(engine[2]);
        add(ev::makeLutOperator("aces2-pinned-lut-sdr100",
            "pinned ACES 2 LUT (OCIO 2.4.2 bake), CPU tetrahedral sampler",
            sdrLut, ev::sdrReferenceCondition()),
            Json{ { "lut", options.sdrLut.filename().generic_string() },
                { "bake", sidecarValidation(options.sdrLut) } }, "pinned");

        // M9c C4: Iridium Neutral (reference white 203 nits, gamut start 0.8) at the
        // same three displays, evaluated directly and through its production table
        // (192^3, shaper fitted to its input clamp, RGBA16F), as OutputLutService bakes.
        struct NeutralSubject {
            std::string key;
            ev::DisplayCondition display;
            col::Aces2Encoding encoding;
            std::shared_ptr<const col::IOutputOperator> op;
            std::shared_ptr<const col::AcesOutputLut> lut;
        };
        std::vector<NeutralSubject> neutral;
        for (const EngineSubject& e : engine) {
            col::OutputOperatorParameters parameters{};
            parameters.peakNits = e.config.parameters.peakLuminanceNits;
            parameters.limitingPrimaries = e.config.parameters.limitingPrimaries;
            parameters.encodingPrimaries = e.config.parameters.encodingPrimaries;
            auto op = col::makeOutputOperator(col::OutputOperator::IridiumNeutral, parameters);
            const ev::LutShape shape{ 192, -10.0f, std::log2(op->traits().inputLimit) };
            std::cerr << "baking Iridium Neutral LUT " << e.config.key << '\n';
            col::AcesOutputLut lut = ev::bakeOperatorLut(*op, e.config.encoding, shape,
                options.threads);
            ev::quantiseLutToHalf(lut);
            neutral.push_back({ e.config.key, e.display, e.config.encoding, std::move(op),
                std::make_shared<const col::AcesOutputLut>(std::move(lut)) });
        }
        // The same displays with gamut compression focused on the cusp's lightness
        // (gamut focus 1), evaluated directly.
        for (const EngineSubject& e : engine) {
            col::OutputOperatorParameters parameters{};
            parameters.peakNits = e.config.parameters.peakLuminanceNits;
            parameters.limitingPrimaries = e.config.parameters.limitingPrimaries;
            parameters.encodingPrimaries = e.config.parameters.encodingPrimaries;
            parameters.gamutCompressionFocus = 1.0f;
            add(ev::makeOutputOperatorEval("neutral-focus1-direct-" + e.config.key,
                "Iridium Neutral, gamut compression toward the cusp lightness (focus 1)",
                col::makeOutputOperator(col::OutputOperator::IridiumNeutral, parameters),
                e.config.encoding, e.display),
                Json{ { "evaluation", "direct" }, { "parameters", Json{
                    { "peak_nits", parameters.peakNits }, { "reference_white_nits", 203.0 },
                    { "gamut_compression_start", 0.8 }, { "gamut_compression_focus", 1.0 } } } },
                "neutral-focus1-direct");
        }
        // Compatibility operators (per channel), evaluated directly at the same displays.
        for (const auto& [id, key, description] : { std::tuple{ col::OutputOperator::AgX,
                 "agx", "AgX (three.js/Blender form; peak-aware window in HDR)" },
                 std::tuple{ col::OutputOperator::KhronosPbrNeutral, "pbr-neutral",
                     "Khronos PBR Neutral (published reference; ceiling peak/white in HDR)" } }) {
            for (const EngineSubject& e : engine) {
                col::OutputOperatorParameters parameters{};
                parameters.peakNits = e.config.parameters.peakLuminanceNits;
                parameters.limitingPrimaries = e.config.parameters.limitingPrimaries;
                parameters.encodingPrimaries = e.config.parameters.encodingPrimaries;
                add(ev::makeOutputOperatorEval(std::string(key) + "-direct-" + e.config.key,
                    description, col::makeOutputOperator(id, parameters), e.config.encoding,
                    e.display),
                    Json{ { "evaluation", "direct" }, { "parameters", Json{
                        { "peak_nits", parameters.peakNits }, { "reference_white_nits", 203.0 } } } },
                    std::string(key) + "-direct");
            }
        }
        for (const NeutralSubject& n : neutral) {
            const Json parameters{ { "peak_nits", n.display.peakNits },
                { "reference_white_nits", 203.0 }, { "gamut_compression_start", 0.8 } };
            add(ev::makeOutputOperatorEval("neutral-direct-" + n.key,
                "Iridium Neutral (IridiumNeutral::evaluate), evaluated directly", n.op,
                n.encoding, n.display),
                Json{ { "evaluation", "direct" }, { "parameters", parameters } }, "neutral-direct");
            add(ev::makeLutOperator("neutral-lut192-" + n.key,
                "Iridium Neutral baked as OutputLutService bakes (192^3 RGBA16F, shaper "
                "fitted to its input clamp), CPU tetrahedral sampler", n.lut, n.display),
                Json{ { "evaluation", "generated 192^3 RGBA16F LUT" },
                    { "parameters", parameters } }, "neutral-lut192");
        }
        const auto find = [&](const std::string& name) -> const OperatorUnderTest& {
            for (const OperatorUnderTest& subject : subjects) {
                if (subject.op.name == name) return subject;
            }
            throw std::runtime_error("no operator " + name);
        };

        Json report;
        report["schema"] = Schema;
        report["config"] = Json{ { "seed", options.seed },
            { "random_samples", options.randomSamples },
            { "gamut_samples", options.gamutSamples },
            { "node_stride", options.nodeStride },
            { "precision_samples", options.noPrecision ? 0 : options.precisionSamples },
            { "scene_convention", "exposed scene-linear ACEScg; 0.18 = mid grey; scene "
                "colorimetry via Bradford D60->D65" },
            { "hue_valid_chroma", { { "absolute_ictcp", HueValidAbsoluteChroma },
                { "relative_to_sweep_max", HueValidRelativeChroma } } } };
        report["operators"] = Json::array();
        for (const OperatorUnderTest& subject : subjects) {
            std::cerr << "evaluating " << subject.op.name << '\n';
            Json headline;
            Json results;
            results["hue_drift"] = evaluateHueDrift(subject);
            for (const Json& s : results["hue_drift"]["summary"]) {
                const double saturation = s["saturation"].get<double>();
                if (saturation == 0.5) {
                    headline["hue_drift_max_sat_0_5"] = s["ictcp_max_over_hues"];
                    headline["hue_drift_jmh_max_sat_0_5"] = s["jmh_max_over_hues"];
                }
                if (saturation == 1.0) {
                    headline["hue_drift_max_sat_1_0"] = s["ictcp_max_over_hues"];
                    headline["hue_drift_jmh_max_sat_1_0"] = s["jmh_max_over_hues"];
                }
            }
            results["chart"] = evaluateChart(subject, headline);
            Json gamut;
            results["ramps"] = evaluateRamps(subject, headline, gamut);
            results["neutral_and_gamut"] = evaluateNeutralAndGamut(subject, options.seed,
                options.gamutSamples, headline, gamut);
            report["operators"].push_back(Json{ { "name", subject.op.name },
                { "family", subject.family },
                { "description", subject.op.description },
                { "display", displayJson(subject.op.display) },
                { "source", subject.source }, { "headline", headline },
                { "results", results } });
        }

        report["hdr_sdr_agreement"] = Json::array();
        for (const OperatorUnderTest& hdr : subjects) {
            if (!hdr.op.display.isHdr()) continue;
            for (const OperatorUnderTest& sdr : subjects) {
                if (sdr.op.display.isHdr() || sdr.family != hdr.family) continue;
                std::cerr << "agreement " << hdr.op.name << " vs " << sdr.op.name << '\n';
                report["hdr_sdr_agreement"].push_back(evaluateAgreement(hdr, sdr));
            }
        }

        // f. LUT interpolation against direct evaluation: each engine configuration's
        // generated 128^3 LUT against its own direct evaluation (dense random,
        // gamut-edge, and at node inputs, where the two must agree), and the pinned
        // OCIO LUTs against the engine's direct evaluation of the same display.
        Json comparisons = Json::array();
        const SampleSet dense = denseRandomSet(options.seed, options.randomSamples);
        const SampleSet edge = gamutEdgeSet(options.seed, options.randomSamples);
        for (const EngineSubject& e : engine) {
            const OperatorUnderTest& direct = find("engine-aces2-direct-" + e.config.key);
            const OperatorUnderTest& lut = find("engine-aces2-lut128-" + e.config.key);
            std::cerr << "LUT vs direct " << e.config.key << '\n';
            comparisons.push_back(compareOperators(lut, direct, dense));
            comparisons.push_back(compareOperators(lut, direct, edge));
            comparisons.push_back(compareOperators(lut, direct, nodeSet(*e.lut, options.nodeStride)));
        }
        for (const NeutralSubject& n : neutral) {
            const OperatorUnderTest& direct = find("neutral-direct-" + n.key);
            const OperatorUnderTest& lut = find("neutral-lut192-" + n.key);
            std::cerr << "LUT vs direct neutral " << n.key << '\n';
            comparisons.push_back(compareOperators(lut, direct, dense));
            comparisons.push_back(compareOperators(lut, direct, edge));
        }
        for (const auto& [pinnedName, directName] : { std::pair<const char*, const char*>{
            "aces2-pinned-lut-hdr1000", "engine-aces2-direct-hdr1000" },
            { "aces2-pinned-lut-sdr100", "engine-aces2-direct-sdr100" } }) {
            comparisons.push_back(compareOperators(find(pinnedName), find(directName), dense));
            comparisons.push_back(compareOperators(find(pinnedName), find(directName), edge));
        }
        // Node smoke check of the pinned LUTs (the C2 check: shaper and indexing).
        for (const auto& [name, lut] : { std::pair<const char*, std::shared_ptr<const col::AcesOutputLut>>{
            "aces2-pinned-lut-hdr1000", hdrLut }, { "aces2-pinned-lut-sdr100", sdrLut } }) {
            const OperatorUnderTest& subject = find(name);
            const OperatorUnderTest oracle{ ev::makeLutNodeOracle(
                subject.op.name + ":nodes", lut, subject.op.display),
                DisplayFrame(subject.op.display), Json{}, subject.family };
            comparisons.push_back(compareOperators(subject, oracle,
                nodeSet(*lut, options.nodeStride)));
        }
        Json audits = Json::array();
        audits.push_back(auditLutNodes(*hdrLut, "aces2-pinned-lut-hdr1000"));
        audits.push_back(auditLutNodes(*sdrLut, "aces2-pinned-lut-sdr100"));
        for (const EngineSubject& e : engine) {
            audits.push_back(auditLutNodes(*e.lut, "engine-aces2-lut128-" + e.config.key));
        }
        report["lut_interpolation"] = Json{
            { "status", "LUT against direct evaluation: the engine ACES 2's generated "
                "128^3 LUTs (baked as OutputLutService bakes) against Aces2OutputTransform "
                "evaluated directly, both clamped to [0, 1] encoded; the pinned OCIO LUTs "
                "against the engine's direct evaluation (oracle residual plus "
                "interpolation); and the pinned LUTs' node smoke check. The full study "
                "over sizes, shapers and formats is the LUT precision section." },
            { "sample_sets", Json::array({
                Json{ { "name", dense.name }, { "definition", dense.definition },
                    { "samples", dense.inputs.size() } },
                Json{ { "name", edge.name }, { "definition", edge.definition },
                    { "samples", edge.inputs.size() } } }) },
            { "comparisons", comparisons },
            { "node_audit_definition", "Encoded node range, and nodes whose value differs "
                "from the mean of their six axis neighbours (edge-clamped) by more than "
                "0.02 / 0.1 / 0.5 in any channel; > 0.5 is listed as defective. The "
                "sampler clamps its interpolated result to [0, 1]." },
            { "node_audit", audits },
            { "bake_sidecar_validation", Json::array() } };
        for (const OperatorUnderTest& subject : subjects) {
            if (subject.family != "pinned") continue;
            Json entry = subject.source["bake"];
            entry["operator"] = subject.op.name;
            report["lut_interpolation"]["bake_sidecar_validation"].push_back(entry);
        }

        if (!options.noPrecision) {
            ev::LutPrecisionOptions precision;
            precision.seed = options.seed;
            precision.randomSamples = options.precisionSamples;
            precision.edgeSamples = options.precisionSamples;
            precision.threads = options.threads;
            precision.manifest = options.manifest;
            report["lut_precision"] = ev::runLutPrecisionStudy(precision);
        }

        {
            std::ofstream output(reportPath, std::ios::binary);
            output << report.dump(2) << '\n';
            if (!output) throw std::runtime_error("failed to write " + reportPath.generic_string());
        }
        {
            std::ofstream output(summaryPath, std::ios::binary);
            output << markdownSummary(report);
            if (!output) throw std::runtime_error("failed to write " + summaryPath.generic_string());
        }
        std::cout << "wrote " << reportPath.generic_string() << " and "
            << summaryPath.generic_string() << '\n';
        return 0;
    }

} // namespace

int main(int argc, char** argv) {
    try {
        return run(parse(argc, argv));
    }
    catch (const std::exception& error) {
        std::cerr << "IridiumColorEval: " << error.what() << '\n';
        printUsage(std::cerr);
        return 2;
    }
}
