// LUT precision study (M9c C3, lane L-precision; ADR-0018 decision 7).
//
// For each engine ACES 2 configuration (HDR 1000, HDR 460, SDR 100) this bakes output
// LUTs exactly as OutputLutService does (LutPrecision.h), at several sizes, shaper
// ranges and node formats, samples them through the engine's CPU tetrahedral sampler
// (Color::sampleAcesOutputLutEncoded, the output pass's twin), and compares with the
// direct evaluation of the same transform:
//  - in the encoded domain (PQ or sRGB code values, clamped to [0, 1] on both sides,
//    as an integer target receives them);
//  - as Delta E ITP (HDR) or CIEDE2000 (SDR, white = 100 nits), the visibility
//    threshold being 1.
// Sample sets: dense random in shaper space (the whole LUT domain), gamut-edge
// targeted (one or two channels within three cells of zero), the engine colour
// fixtures' patch values, the chart swept over exposure, and saturated emissive-like
// sweeps on the Rec.709, P3 and AP1 hexcones. Errors are characterised by input hue
// (ACES 2 JMh), input chroma, exposure and where the direct output lies (interior,
// limiting-gamut boundary, peak). Deterministic: fixed seeds, no timings in the JSON.

#include "LutPrecisionStudy.h"

#include "LutPrecision.h"

#include "renderer/color/ColorScience.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace Iridium::ColorEval {
namespace {

    using Json = nlohmann::ordered_json;
    namespace col = Iridium::Color;
    using col::Mat3;
    using col::Vec3;
    using F3 = std::array<float, 3>;

    constexpr double MidGrey = 0.18;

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

    std::string fixed(double value, int precision) {
        std::ostringstream stream;
        stream << std::fixed << std::setprecision(precision) << value;
        return stream.str();
    }

    std::string sci(double value, int precision) {
        std::ostringstream stream;
        stream << std::scientific << std::setprecision(precision) << value;
        return stream.str();
    }

    Json toJson(const F3& v) { return Json::array({ v[0], v[1], v[2] }); }

    // ------------------------------------------------------------ distributions

    Json distribution(std::vector<double> values) {
        Json out{ { "count", values.size() } };
        if (values.empty()) return out;
        std::sort(values.begin(), values.end());
        double sum = 0.0;
        size_t over1 = 0, over2 = 0, over5 = 0;
        for (const double v : values) {
            sum += v;
            over1 += v > 1.0;
            over2 += v > 2.0;
            over5 += v > 5.0;
        }
        const auto at = [&](double q) {
            return values[static_cast<size_t>(q * static_cast<double>(values.size() - 1))];
        };
        const double n = static_cast<double>(values.size());
        out["mean"] = sum / n;
        out["p50"] = at(0.5);
        out["p99"] = at(0.99);
        out["p99_9"] = at(0.999);
        out["max"] = values.back();
        out["fraction_over_1"] = static_cast<double>(over1) / n;
        out["fraction_over_2"] = static_cast<double>(over2) / n;
        out["fraction_over_5"] = static_cast<double>(over5) / n;
        return out;
    }

    // ------------------------------------------------------------ sample sets

    struct SampleSet {
        std::string name;
        std::string definition;
        std::vector<F3> inputs;
    };

    // Shaper coordinate u in [0, 1] -> scene value (the engine shaper's inverse).
    float shaperInverse(double u) {
        return static_cast<float>(std::max(0.0, std::exp2(EngineLutMinimumLog2 +
            u * (EngineLutMaximumLog2 - EngineLutMinimumLog2)) - std::exp2(EngineLutMinimumLog2)));
    }

    SampleSet denseRandomSet(uint64_t seed, size_t count) {
        SampleSet set{ "dense-random", "uniform per channel in the engine shaper's log2 "
            "space over [2^-10, 2^16] (the whole LUT domain; mostly very saturated, as "
            "independent channels rarely agree)", {} };
        SplitMix64 rng{ seed ^ 0x9E5C1510ull };
        set.inputs.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            set.inputs.push_back({ shaperInverse(rng.uniform()), shaperInverse(rng.uniform()),
                shaperInverse(rng.uniform()) });
        }
        return set;
    }

    SampleSet gamutEdgeSet(uint64_t seed, size_t count) {
        SampleSet set{ "gamut-edge", "shaper-space random with one channel (and with "
            "probability 0.5 a second) within the first three 128-node cells of zero: the "
            "AP1 gamut faces, where M1.6c saw large interpolation errors", {} };
        SplitMix64 rng{ seed ^ 0x0ED6E5ull };
        constexpr double EdgeCells = 3.0 / 127.0;
        set.inputs.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            std::array<double, 3> u{ rng.uniform(), rng.uniform(), rng.uniform() };
            const size_t first = static_cast<size_t>(rng.next() % 3u);
            u[first] = EdgeCells * rng.uniform();
            if (rng.uniform() < 0.5) u[(first + 1u + rng.next() % 2u) % 3u] = EdgeCells * rng.uniform();
            set.inputs.push_back({ shaperInverse(u[0]), shaperInverse(u[1]), shaperInverse(u[2]) });
        }
        return set;
    }

    std::vector<std::pair<std::string, F3>> manifestPatches(const std::filesystem::path& path) {
        std::ifstream input(path);
        if (!input) throw std::runtime_error("cannot open colour manifest " + path.generic_string());
        const Json manifest = Json::parse(input);
        std::vector<std::pair<std::string, F3>> patches;
        for (const Json& fixture : manifest.at("fixtures")) {
            const Json& evaluation = fixture.at("color_evaluation");
            const std::string key = evaluation.at("key").get<std::string>();
            for (const Json& patch : evaluation.at("patches")) {
                const Json& v = patch.at("exposed_acescg");
                patches.push_back({ key + ":" + patch.at("id").get<std::string>(),
                    F3{ v[0].get<float>(), v[1].get<float>(), v[2].get<float>() } });
            }
        }
        return patches;
    }

    SampleSet fixtureSet(const std::vector<std::pair<std::string, F3>>& patches) {
        SampleSet set{ "fixtures", "every patch of the engine colour fixtures "
            "(CF-chart, CF-ramps, CF-bright-room) at its exposed ACEScg value "
            "(assets/benchmarks/m9c/color-manifest.v1.json)", {} };
        for (const auto& patch : patches) set.inputs.push_back(patch.second);
        return set;
    }

    SampleSet chartSweepSet(const std::vector<std::pair<std::string, F3>>& patches) {
        SampleSet set{ "chart-exposure-sweep", "the 26 CF-chart patches (exposed so "
            "neutral 5 = 0.18) scaled by 2^s, s = -6..+8 stops in 1/8-stop steps", {} };
        for (const auto& [name, value] : patches) {
            if (name.rfind("CF-chart:", 0) != 0) continue;
            for (int i = 0; i <= 112; ++i) {
                const float scale = static_cast<float>(std::exp2(-6.0 + i / 8.0));
                set.inputs.push_back({ value[0] * scale, value[1] * scale, value[2] * scale });
            }
        }
        return set;
    }

    Vec3 hexcone(double hueDegrees, double saturation) {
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

    SampleSet emissiveSet() {
        SampleSet set{ "saturated-emissive", "saturated emissive-like colours: 36 hues on "
            "the linear Rec.709, P3-D65 and AP1 (ACEScg) hexcones at HSV saturation 1.0 "
            "and 0.8 (Rec.709/P3 converted to ACEScg with Bradford D65->D60), scaled to "
            "AP1 luminance 0.18 x 2^s, s = -4..+14 stops in 1/16-stop steps", {} };
        const Vec3 ap1Y = col::rgbToXyzMatrix(col::Primaries::Ap1).rows[1];
        const std::array<std::pair<const char*, Mat3>, 3> gamuts{ {
            { "rec709", col::rgbToRgbMatrix(col::Primaries::Rec709, col::Primaries::Ap1) },
            { "p3d65", col::rgbToRgbMatrix(col::Primaries::P3D65, col::Primaries::Ap1) },
            { "ap1", col::identityMatrix() } } };
        for (const auto& gamut : gamuts) {
            for (const double saturation : { 1.0, 0.8 }) {
                for (int h = 0; h < 36; ++h) {
                    const Vec3 acesCg = col::multiply(gamut.second, hexcone(10.0 * h, saturation));
                    const double y = ap1Y[0] * acesCg[0] + ap1Y[1] * acesCg[1] + ap1Y[2] * acesCg[2];
                    for (int i = 0; i <= 288; ++i) {
                        const double scale = MidGrey * std::exp2(-4.0 + i / 16.0) / y;
                        set.inputs.push_back({ static_cast<float>(std::max(0.0, acesCg[0] * scale)),
                            static_cast<float>(std::max(0.0, acesCg[1] * scale)),
                            static_cast<float>(std::max(0.0, acesCg[2] * scale)) });
                    }
                }
            }
        }
        return set;
    }

    // ------------------------------------------------------------ reference

    enum Region : uint8_t { Interior = 0, Boundary = 1, Peak = 2, BoundaryPeak = 3 };
    const char* regionName(uint8_t region) {
        switch (region) {
        case Interior: return "interior";
        case Boundary: return "limiting-gamut boundary";
        case Peak: return "at peak";
        default: return "boundary and peak";
        }
    }

    struct Reference {
        F3 encoded{};
        Vec3 ictcp{};
        Vec3 lab{};
        float hue = 0.0f;       // input JMh hue, degrees
        float colourfulness = 0.0f;
        double saturation = 0.0; // input AP1 (max - min) / max
        double stops = 0.0;      // log2(AP1 luminance / 0.18)
        uint8_t region = Interior;
    };

    struct ConfigContext {
        EngineAces2Config config;
        Color::Aces2OutputTransform transform;
        Mat3 encodingToRec2020;
        Mat3 encodingToXyz;
        Mat3 encodingToLimiting;
        Vec3 labWhite;
        Vec3 ap1Y;
        double outputLimit = 1.0;   // display-linear, 1.0 = 100 nits

        explicit ConfigContext(EngineAces2Config c)
            : config(std::move(c)), transform(config.parameters) {
            const col::ColorPrimaries encoding = config.hdr ? col::Primaries::Rec2020
                : col::Primaries::Rec709;
            const col::ColorPrimaries limiting = config.hdr ? col::Primaries::P3D65
                : col::Primaries::Rec709;
            encodingToRec2020 = col::rgbToRgbMatrix(encoding, col::Primaries::Rec2020);
            encodingToXyz = col::rgbToXyzMatrix(encoding);
            encodingToLimiting = col::rgbToRgbMatrix(encoding, limiting);
            labWhite = col::xyToXyz(col::Whites::D65, 100.0);
            ap1Y = col::rgbToXyzMatrix(col::Primaries::Ap1).rows[1];
            outputLimit = config.parameters.peakLuminanceNits / 100.0;
        }

        [[nodiscard]] Vec3 nits(const F3& encoded) const {
            return { decodeAces2EncodedToNits(encoded[0], config.encoding),
                decodeAces2EncodedToNits(encoded[1], config.encoding),
                decodeAces2EncodedToNits(encoded[2], config.encoding) };
        }

        void perceptual(const F3& encoded, Vec3& ictcp, Vec3& lab) const {
            const Vec3 n = nits(encoded);
            ictcp = col::rec2020NitsToIctcp(col::multiply(encodingToRec2020, n));
            lab = config.hdr ? Vec3{} : col::xyzToLab(col::multiply(encodingToXyz, n), labWhite);
        }

        [[nodiscard]] Reference reference(const F3& input) const {
            Reference r;
            r.encoded = directEncodedClamped(transform, config.encoding, input);
            perceptual(r.encoded, r.ictcp, r.lab);
            const glm::vec3 jmh = Color::aces2InputJMh({ input[0], input[1], input[2] });
            r.hue = jmh.z;
            r.colourfulness = jmh.y;
            const double high = std::max({ input[0], input[1], input[2] });
            const double low = std::min({ input[0], input[1], input[2] });
            r.saturation = high > 0.0 ? (high - low) / high : 0.0;
            const double y = ap1Y[0] * input[0] + ap1Y[1] * input[1] + ap1Y[2] * input[2];
            r.stops = y > 0.0 ? std::log2(y / MidGrey) : -40.0;
            const glm::vec3 linear = transform.evaluate({ input[0], input[1], input[2] });
            const Vec3 limiting = col::multiply(encodingToLimiting,
                Vec3{ linear.x, linear.y, linear.z });
            const double lHigh = std::max({ limiting[0], limiting[1], limiting[2] });
            const double lLow = std::min({ limiting[0], limiting[1], limiting[2] });
            const bool boundary = lHigh > 0.0 && lLow <= 1.0e-3 * lHigh;
            const bool peak = lHigh >= 0.999 * outputLimit;
            r.region = static_cast<uint8_t>((boundary ? Boundary : 0) | (peak ? Peak : 0));
            return r;
        }
    };

    struct Measured {
        std::vector<double> encoded;  // max channel |LUT - direct|
        std::vector<double> primary;  // Delta E ITP (HDR) or CIEDE2000 (SDR)
        std::vector<double> itp;      // Delta E ITP (both)
        std::vector<F3> lutEncoded;
    };

    Measured measure(const ConfigContext& context, const Color::AcesOutputLut& lut,
        const SampleSet& set, const std::vector<Reference>& references) {
        Measured m;
        const size_t n = set.inputs.size();
        m.encoded.resize(n);
        m.primary.resize(n);
        m.itp.resize(n);
        m.lutEncoded.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const F3 value = Color::sampleAcesOutputLutEncoded(lut, set.inputs[i]);
            m.lutEncoded[i] = value;
            const Reference& r = references[i];
            double e = 0.0;
            for (size_t c = 0; c < 3; ++c) {
                e = std::max(e, static_cast<double>(std::abs(value[c] - r.encoded[c])));
            }
            m.encoded[i] = e;
            Vec3 ictcp{}, lab{};
            context.perceptual(value, ictcp, lab);
            m.itp[i] = col::deltaEItp(r.ictcp, ictcp);
            m.primary[i] = context.config.hdr ? m.itp[i] : col::deltaE2000(r.lab, lab);
        }
        return m;
    }

    // ------------------------------------------------------------ characterisation

    // Scans the direct transform across the LUT cell containing `input`: along each
    // axis, 1024 steps from the cell's lower to its upper node with the other two
    // coordinates fixed. A smooth function changes little per step; a step or a
    // near-vertical feature puts most of the cell's change into one step. Reports
    // the largest single-step change (encoded, max channel), the cell's range along
    // that axis, and where in the cell it occurs.
    Json cellScan(const ConfigContext& context, const LutShape& shape, const F3& input) {
        const Color::Aces2OutputTransform& transform = context.transform;
        const Color::Aces2Encoding encoding = context.config.encoding;
        const double span = static_cast<double>(shape.maximumLog2) - shape.minimumLog2;
        const double offset = std::exp2(static_cast<double>(shape.minimumLog2));
        std::array<double, 3> coordinate{};
        for (size_t c = 0; c < 3; ++c) {
            coordinate[c] = std::clamp((std::log2(std::max(0.0, static_cast<double>(input[c])) + offset) -
                shape.minimumLog2) / span, 0.0, 1.0) * (shape.size - 1);
        }
        const auto valueAt = [&](double cellCoordinate) {
            return static_cast<float>(std::max(0.0, std::exp2(shape.minimumLog2 +
                cellCoordinate / (shape.size - 1) * span) - offset));
        };
        double steepest = 0.0, steepestRange = 0.0, steepestAt = 0.0;
        int steepestAxis = 0;
        constexpr int Steps = 1024;
        for (int axis = 0; axis < 3; ++axis) {
            const double lower = std::min(std::floor(coordinate[axis]), shape.size - 2.0);
            F3 point = input;
            F3 previous{};
            double low = 1e30, high = -1e30, largest = 0.0, largestAt = 0.0;
            for (int k = 0; k <= Steps; ++k) {
                point[axis] = valueAt(lower + static_cast<double>(k) / Steps);
                const F3 v = directEncodedClamped(transform, encoding, point);
                for (size_t c = 0; c < 3; ++c) {
                    low = std::min(low, static_cast<double>(v[c]));
                    high = std::max(high, static_cast<double>(v[c]));
                }
                if (k > 0) {
                    double step = 0.0;
                    for (size_t c = 0; c < 3; ++c) step = std::max(step, static_cast<double>(std::abs(v[c] - previous[c])));
                    if (step > largest) {
                        largest = step;
                        largestAt = static_cast<double>(k) / Steps;
                    }
                }
                previous = v;
            }
            if (largest > steepest) {
                steepest = largest;
                steepestRange = high - low;
                steepestAt = largestAt;
                steepestAxis = axis;
            }
        }
        // Zoom into the steepest step 1024x: a continuous steep feature spreads its
        // change over the finer steps; a jump keeps it in one step.
        double refined = 0.0;
        F3 before{}, after{};
        {
            const double lower = std::min(std::floor(coordinate[steepestAxis]), shape.size - 2.0);
            const double start = lower + steepestAt - 1.0 / Steps;
            F3 point = input;
            F3 previous{};
            for (int k = 0; k <= Steps; ++k) {
                point[steepestAxis] = valueAt(start + static_cast<double>(k) / (Steps * Steps));
                const F3 v = directEncodedClamped(transform, encoding, point);
                if (k > 0) {
                    double step = 0.0;
                    for (size_t c = 0; c < 3; ++c) step = std::max(step, static_cast<double>(std::abs(v[c] - previous[c])));
                    if (step > refined) {
                        refined = step;
                        after = point;
                        before = point;
                        before[steepestAxis] = valueAt(start + static_cast<double>(k - 1) / (Steps * Steps));
                    }
                }
                previous = v;
            }
        }
        // Both sides of the steepest refined step: input JMh (AP0 model) and output
        // JMh (limiting model), to say which part of the transform changes there.
        const auto side = [&](const F3& point) {
            const glm::vec3 in = Color::aces2InputJMh({ point[0], point[1], point[2] });
            const glm::vec3 linear = transform.evaluate({ point[0], point[1], point[2] });
            const Vec3 limiting = col::multiply(context.encodingToLimiting,
                Vec3{ linear.x, linear.y, linear.z });
            const glm::vec3 out = Color::aces2RgbToJMh({ static_cast<float>(limiting[0]),
                static_cast<float>(limiting[1]), static_cast<float>(limiting[2]) },
                context.config.parameters.limitingPrimaries);
            return Json{ { "input", toJson(point) }, { "input_jmh", Json::array({ in.x, in.y, in.z }) },
                { "output_limiting_rgb", Json::array({ limiting[0], limiting[1], limiting[2] }) },
                { "output_jmh", Json::array({ out.x, out.y, out.z }) } };
        };
        return Json{ { "steepest_step_encoded", steepest },
            { "steepest_step_refined_encoded", refined },
            { "refined_step_before", side(before) }, { "refined_step_after", side(after) },
            { "axis", std::string(1, "rgb"[steepestAxis]) },
            { "at_cell_fraction", steepestAt }, { "range_along_axis_encoded", steepestRange },
            { "step_share_of_range", steepestRange > 0.0 ? steepest / steepestRange : 0.0 } };
    }

    // A step of the direct transform within 1/1048576 of a cell larger than this
    // (encoded) is a discontinuity, not a steep slope.
    constexpr double JumpThresholdEncoded = 1.0e-3;

    struct Bin {
        std::string label;
        std::vector<double> errors;
    };

    Json binsJson(std::vector<Bin>& bins, size_t total, size_t visibleTotal) {
        Json out = Json::array();
        for (Bin& bin : bins) {
            if (bin.errors.empty()) continue;
            const size_t visible = static_cast<size_t>(std::count_if(bin.errors.begin(),
                bin.errors.end(), [](double v) { return v > 1.0; }));
            Json d = distribution(std::move(bin.errors));
            out.push_back(Json{ { "bin", bin.label },
                { "fraction_of_set", d["count"].get<double>() / std::max<double>(1.0, static_cast<double>(total)) },
                { "count", d["count"] },
                { "fraction_over_1", d["fraction_over_1"] },
                { "share_of_set_over_1", visibleTotal ? static_cast<double>(visible) / visibleTotal : 0.0 },
                { "p99", d["p99"] }, { "max", d["max"] }, { "mean", d["mean"] } });
        }
        return out;
    }

    Json characterise(const SampleSet& set, const std::vector<Reference>& references,
        const Measured& measured, bool hdr, const ConfigContext& context, const LutShape& shape) {
        const size_t n = set.inputs.size();
        std::vector<Bin> hue(13), saturation(5), exposure(7), region(4);
        for (int i = 0; i < 12; ++i) hue[i].label = "h " + std::to_string(30 * i) + "-" + std::to_string(30 * i + 30);
        hue[12].label = "neutral (sat < 0.02)";
        const std::array<double, 6> satEdges{ 0.0, 0.1, 0.5, 0.9, 0.99, 1.01 };
        for (int i = 0; i < 5; ++i) saturation[i].label = "sat " + fixed(satEdges[i], 2) + "-" + fixed(std::min(1.0, satEdges[i + 1]), 2);
        const std::array<double, 8> stopEdges{ -1e9, -6.0, -2.0, 2.0, 6.0, 10.0, 14.0, 1e9 };
        const std::array<const char*, 7> stopLabels{ "< -6 stops", "-6..-2", "-2..+2", "+2..+6",
            "+6..+10", "+10..+14", ">= +14" };
        for (int i = 0; i < 7; ++i) exposure[i].label = stopLabels[i];
        for (uint8_t i = 0; i < 4; ++i) region[i].label = regionName(i);
        size_t visibleTotal = 0, visibleInJumpCells = 0;
        for (size_t i = 0; i < n; ++i) {
            const Reference& r = references[i];
            const double e = measured.primary[i];
            visibleTotal += e > 1.0;
            // Does the direct transform itself jump inside this sample's cell (the
            // LUT then spreads a step of the reference over one cell)? A continuous
            // function changes by ~1e-5 or less per 1/1048576 cell; jumps measured
            // here are ~1e-2.
            if (e > 1.0 && cellScan(context, shape, set.inputs[i])["steepest_step_refined_encoded"]
                .get<double>() > JumpThresholdEncoded) {
                ++visibleInJumpCells;
            }
            const int hueBin = r.saturation < 0.02 ? 12 : std::clamp(static_cast<int>(r.hue / 30.0f), 0, 11);
            hue[hueBin].errors.push_back(e);
            for (int b = 0; b < 5; ++b) {
                if (r.saturation >= satEdges[b] && r.saturation < satEdges[b + 1]) {
                    saturation[b].errors.push_back(e);
                    break;
                }
            }
            for (int b = 0; b < 7; ++b) {
                if (r.stops >= stopEdges[b] && r.stops < stopEdges[b + 1]) {
                    exposure[b].errors.push_back(e);
                    break;
                }
            }
            region[r.region].errors.push_back(e);
        }
        // Worst samples.
        std::vector<size_t> order(n);
        for (size_t i = 0; i < n; ++i) order[i] = i;
        const size_t worstCount = std::min<size_t>(12, n);
        std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(worstCount), order.end(),
            [&](size_t a, size_t b) {
                return measured.primary[a] != measured.primary[b] ? measured.primary[a] > measured.primary[b] : a < b;
            });
        Json worst = Json::array();
        for (size_t k = 0; k < worstCount; ++k) {
            const size_t i = order[k];
            const Reference& r = references[i];
            worst.push_back(Json{ { "input_acescg", toJson(set.inputs[i]) },
                { "input_jmh_hue", r.hue }, { "input_jmh_m", r.colourfulness },
                { "input_saturation", r.saturation }, { "stops", r.stops },
                { "output_region", regionName(r.region) },
                { "direct_encoded", toJson(r.encoded) }, { "lut_encoded", toJson(measured.lutEncoded[i]) },
                { hdr ? "delta_e_itp" : "delta_e_2000", measured.primary[i] },
                { "encoded_error", measured.encoded[i] },
                { "direct_cell_scan", cellScan(context, shape, set.inputs[i]) } });
        }
        return Json{ { "samples_over_1", visibleTotal },
            { "samples_over_1_in_cells_where_direct_jumps", visibleInJumpCells },
            { "fraction_over_1_excluding_jump_cells", static_cast<double>(visibleTotal - visibleInJumpCells) /
                std::max<double>(1.0, static_cast<double>(n)) },
            { "by_input_hue_jmh", binsJson(hue, n, visibleTotal) },
            { "by_input_saturation", binsJson(saturation, n, visibleTotal) },
            { "by_exposure", binsJson(exposure, n, visibleTotal) },
            { "by_output_region", binsJson(region, n, visibleTotal) },
            { "worst", worst } };
    }

    // ------------------------------------------------------------ variants

    struct Variant {
        std::string name;
        LutShape shape;
        bool half = false;          // RGBA16F nodes
        bool characterise = false;
        std::string note;
    };

    std::vector<Variant> variantsFor(const ConfigContext& context) {
        const float fitMax = std::log2(context.transform.summary().forwardLimit);
        const std::string fit = fixed(fitMax, 2);
        return {
            { "128 log2[-10,16] f32", { 128, -10.0f, 16.0f }, false, true,
              "the engine today (OutputLutService, output.frag)" },
            { "128 log2[-10," + fit + "] f32", { 128, -10.0f, fitMax }, false, true,
              "shaper top at the transform's input clamp (forwardLimit); beyond it the "
              "transform is constant per channel, which the sampler's coordinate clamp "
              "reproduces" },
            { "128 log2[-8," + fit + "] f32", { 128, -8.0f, fitMax }, false, false,
              "as above with the bottom raised two stops" },
            { "160 log2[-10," + fit + "] f32", { 160, -10.0f, fitMax }, false, false, "" },
            { "192 log2[-10,16] f32", { 192, -10.0f, 16.0f }, false, false, "" },
            { "192 log2[-10,16] f16", { 192, -10.0f, 16.0f }, true, false, "" },
            { "192 log2[-10," + fit + "] f32", { 192, -10.0f, fitMax }, false, true, "" },
            { "192 log2[-10," + fit + "] f16", { 192, -10.0f, fitMax }, true, false, "" },
            { "256 log2[-10," + fit + "] f32", { 256, -10.0f, fitMax }, false, false, "" },
            { "256 log2[-10,16] f32", { 256, -10.0f, 16.0f }, false, true, "" },
            { "256 log2[-10,16] f16", { 256, -10.0f, 16.0f }, true, false, "" },
        };
    }

    double lutMegabytes(uint32_t size, bool half) {
        return static_cast<double>(size) * size * size * (half ? 8.0 : 16.0) / 1.0e6;
    }

} // namespace

nlohmann::ordered_json runLutPrecisionStudy(const LutPrecisionOptions& options) {
    const auto patches = manifestPatches(options.manifest);
    std::vector<SampleSet> sets;
    sets.push_back(denseRandomSet(options.seed, options.randomSamples));
    sets.push_back(gamutEdgeSet(options.seed, options.edgeSamples));
    sets.push_back(fixtureSet(patches));
    sets.push_back(chartSweepSet(patches));
    sets.push_back(emissiveSet());

    Json setsJson = Json::array();
    for (const SampleSet& set : sets) {
        setsJson.push_back(Json{ { "name", set.name }, { "definition", set.definition },
            { "samples", set.inputs.size() } });
    }

    Json configs = Json::array();
    for (const EngineAces2Config& config : { engineHdrConfig(1000.0f), engineHdrConfig(460.0f),
        engineSdrConfig() }) {
        const ConfigContext context(config);
        std::cerr << "precision " << config.key << ": references\n";
        std::vector<std::vector<Reference>> references;
        for (const SampleSet& set : sets) {
            std::vector<Reference> r;
            r.reserve(set.inputs.size());
            for (const F3& input : set.inputs) r.push_back(context.reference(input));
            references.push_back(std::move(r));
        }
        // Where the direct outputs lie, per set (independent of the LUT).
        Json regions = Json::array();
        for (size_t s = 0; s < sets.size(); ++s) {
            std::array<size_t, 4> counts{};
            for (const Reference& r : references[s]) ++counts[r.region];
            Json entry{ { "set", sets[s].name } };
            for (uint8_t k = 0; k < 4; ++k) {
                entry[regionName(k)] = static_cast<double>(counts[k]) /
                    std::max<double>(1.0, static_cast<double>(references[s].size()));
            }
            regions.push_back(entry);
        }

        Json variants = Json::array();
        for (const Variant& variant : variantsFor(context)) {
            const auto started = std::chrono::steady_clock::now();
            Color::AcesOutputLut lut = bakeEngineLut(context.transform, config.encoding,
                variant.shape, options.threads);
            const double bakeSeconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - started).count();
            if (variant.half) quantiseLutToHalf(lut);
            std::cerr << "  " << variant.name << ": baked in " << fixed(bakeSeconds, 2)
                      << " s (" << options.threads << " threads requested)\n";
            Json perSet = Json::array();
            for (size_t s = 0; s < sets.size(); ++s) {
                const Measured m = measure(context, lut, sets[s], references[s]);
                Json entry{ { "set", sets[s].name },
                    { "encoded_error", distribution(m.encoded) },
                    { config.hdr ? "delta_e_itp" : "delta_e_2000", distribution(m.primary) } };
                if (!config.hdr) entry["delta_e_itp"] = distribution(m.itp);
                if (variant.characterise && (s == 0 || s == 1 || s == 4)) {
                    entry["characterisation"] = characterise(sets[s], references[s], m, config.hdr,
                        context, variant.shape);
                }
                perSet.push_back(std::move(entry));
            }
            variants.push_back(Json{ { "name", variant.name }, { "size", variant.shape.size },
                { "minimum_log2", variant.shape.minimumLog2 },
                { "maximum_log2", variant.shape.maximumLog2 },
                { "node_format", variant.half ? "RGBA16F" : "RGBA32F" },
                { "memory_megabytes", lutMegabytes(variant.shape.size, variant.half) },
                { "cell_stops", (variant.shape.maximumLog2 - variant.shape.minimumLog2) /
                    static_cast<double>(variant.shape.size - 1) },
                { "fits_2d_tiling_16384", variant.shape.size * variant.shape.size <= 16384u },
                { "note", variant.note }, { "sets", perSet } });
        }
        const Color::Aces2TransformSummary summary = context.transform.summary();
        configs.push_back(Json{ { "config", config.key }, { "hdr", config.hdr },
            { "peak_nits", config.parameters.peakLuminanceNits },
            { "encoding", config.hdr ? "st2084-pq rec2020 (limiting p3-d65)" : "srgb-piecewise rec709" },
            { "primary_metric", config.hdr ? "delta_e_itp" : "delta_e_2000" },
            { "code_value_scale", config.hdr ? 1023.0 : 255.0 },
            { "input_clamp_forward_limit", summary.forwardLimit },
            { "direct_output_regions", regions },
            { "variants", variants } });
    }
    return Json{
        { "definition", "Engine ACES 2 LUTs baked as OutputLutService bakes (node values "
            "evaluateEncoded at the log2-offset shaper nodes, tiled layout), sampled with "
            "Color::sampleAcesOutputLutEncoded (the output pass's CPU twin), against the "
            "direct evaluation clamped to [0, 1] encoded. Encoded error = max channel |LUT "
            "- direct| in code-value units of [0, 1] (x1023 = 10-bit PQ codes, x255 = 8-bit "
            "sRGB codes). Delta E ITP for HDR (BT.2124), CIEDE2000 for SDR with a "
            "100-nit D65 white; 1 is the visibility threshold. RGBA16F variants round the "
            "nodes to half precision. Output regions classify the direct output in "
            "limiting-primaries linear RGB: boundary = min <= 1e-3 max, peak = max >= "
            "0.999 peak. Input hue = ACES 2 JMh hue (aces2InputJMh); input saturation = "
            "AP1 (max - min) / max; stops = log2(AP1 luminance / 0.18)." },
        { "sample_sets", setsJson },
        { "configurations", configs } };
}

std::string lutPrecisionMarkdown(const nlohmann::ordered_json& study) {
    std::ostringstream md;
    md << "\n## LUT precision study (ADR-0018 decision 7)\n\n"
       << study["definition"].get<std::string>() << "\n\nSample sets:\n\n";
    for (const Json& set : study["sample_sets"]) {
        md << "- `" << set["name"].get<std::string>() << "` (" << set["samples"].get<size_t>()
           << "): " << set["definition"].get<std::string>() << "\n";
    }
    for (const Json& config : study["configurations"]) {
        const bool hdr = config["hdr"].get<bool>();
        const std::string metric = config["primary_metric"].get<std::string>();
        const double codes = config["code_value_scale"].get<double>();
        md << "\n### " << config["config"].get<std::string>() << " (" << metric
           << "; encoded error in " << (hdr ? "10-bit PQ" : "8-bit sRGB")
           << " codes; input clamp " << fixed(config["input_clamp_forward_limit"].get<double>(), 1)
           << ")\n\n| Variant | MB | Cell (stops) | Set | Codes p99 / p99.9 / max | "
           << (hdr ? "dE ITP" : "dE2000") << " mean / p99 / p99.9 / max | > 1 | > 2 |\n"
           << "|---|---|---|---|---|---|---|---|\n";
        for (const Json& variant : config["variants"]) {
            for (const Json& set : variant["sets"]) {
                const Json& e = set["encoded_error"];
                const Json& d = set[metric];
                md << "| " << variant["name"].get<std::string>() << " | "
                   << fixed(variant["memory_megabytes"].get<double>(), 0) << " | "
                   << fixed(variant["cell_stops"].get<double>(), 3) << " | "
                   << set["set"].get<std::string>() << " | "
                   << fixed(codes * e["p99"].get<double>(), 2) << " / "
                   << fixed(codes * e["p99_9"].get<double>(), 2) << " / "
                   << fixed(codes * e["max"].get<double>(), 1) << " | "
                   << fixed(d["mean"].get<double>(), 3) << " / " << fixed(d["p99"].get<double>(), 2)
                   << " / " << fixed(d["p99_9"].get<double>(), 2) << " / "
                   << fixed(d["max"].get<double>(), 1) << " | "
                   << sci(d["fraction_over_1"].get<double>(), 2) << " | "
                   << sci(d["fraction_over_2"].get<double>(), 2) << " |\n";
            }
        }
        md << "\nDirect-output regions per set:\n\n| Set | interior | boundary | peak | both |\n|---|---|---|---|---|\n";
        for (const Json& r : config["direct_output_regions"]) {
            md << "| " << r["set"].get<std::string>() << " | "
               << fixed(100.0 * r["interior"].get<double>(), 1) << "% | "
               << fixed(100.0 * r["limiting-gamut boundary"].get<double>(), 1) << "% | "
               << fixed(100.0 * r["at peak"].get<double>(), 1) << "% | "
               << fixed(100.0 * r["boundary and peak"].get<double>(), 1) << "% |\n";
        }
        for (const Json& variant : config["variants"]) {
            for (const Json& set : variant["sets"]) {
                if (!set.contains("characterisation")) continue;
                const Json& c = set["characterisation"];
                md << "\nWhere the error lies: " << variant["name"].get<std::string>() << ", `"
                   << set["set"].get<std::string>() << "` (" << c["samples_over_1"].get<size_t>()
                   << " samples over 1, of which " << c["samples_over_1_in_cells_where_direct_jumps"].get<size_t>()
                   << " lie in cells where the direct transform itself jumps; excluding those, "
                   << sci(c["fraction_over_1_excluding_jump_cells"].get<double>(), 2)
                   << " of the set is over 1):\n\n| Binning | Bin | Share of set | > 1 within bin | Share of all > 1 | p99 | max |\n|---|---|---|---|---|---|---|\n";
                for (const char* binning : { "by_output_region", "by_input_saturation", "by_exposure", "by_input_hue_jmh" }) {
                    for (const Json& bin : c[binning]) {
                        md << "| " << binning << " | " << bin["bin"].get<std::string>() << " | "
                           << fixed(100.0 * bin["fraction_of_set"].get<double>(), 2) << "% | "
                           << fixed(100.0 * bin["fraction_over_1"].get<double>(), 3) << "% | "
                           << fixed(100.0 * bin["share_of_set_over_1"].get<double>(), 1) << "% | "
                           << fixed(bin["p99"].get<double>(), 2) << " | "
                           << fixed(bin["max"].get<double>(), 1) << " |\n";
                    }
                }
                md << "\nWorst samples:\n\n";
                for (const Json& w : c["worst"]) {
                    md << "- input " << w["input_acescg"].dump() << " (JMh h "
                       << fixed(w["input_jmh_hue"].get<double>(), 1) << ", sat "
                       << fixed(w["input_saturation"].get<double>(), 3) << ", "
                       << fixed(w["stops"].get<double>(), 2) << " stops, "
                       << w["output_region"].get<std::string>() << "): direct "
                       << w["direct_encoded"].dump() << ", LUT " << w["lut_encoded"].dump()
                       << ", " << metric << " " << fixed(w[metric].get<double>(), 2)
                       << "; direct across the cell: steepest 1/1024-cell step "
                       << fixed(w["direct_cell_scan"]["steepest_step_encoded"].get<double>(), 4)
                       << " (" << w["direct_cell_scan"]["axis"].get<std::string>() << " at "
                       << fixed(w["direct_cell_scan"]["at_cell_fraction"].get<double>(), 3)
                       << "; 1/1048576-cell step " << sci(w["direct_cell_scan"]["steepest_step_refined_encoded"].get<double>(), 2)
                       << ") of range " << fixed(w["direct_cell_scan"]["range_along_axis_encoded"].get<double>(), 4)
                       << "\n";
                }
            }
        }
    }
    return md.str();
}

} // namespace Iridium::ColorEval
