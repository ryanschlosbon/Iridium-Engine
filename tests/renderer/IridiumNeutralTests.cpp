// Iridium Neutral output operator (M9c C4, ADR-0018 decision 3): colorimetric below
// the knee, the knee and shoulder rules, monotonic exposure ramps, constant hue
// through tone and gamut compression, bounds at every peak, and the operator factory.

#include "renderer/color/IridiumNeutral.h"
#include "renderer/color/OutputOperator.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {

    using namespace Iridium::Color;

    int g_failures = 0;

    void check(bool condition, const char* what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++g_failures;
        }
    }

    OutputOperatorParameters hdr(float peak, float white = 203.0f) {
        OutputOperatorParameters p;
        p.peakNits = peak;
        p.limitingPrimaries = Aces2Gamut::P3D65;
        p.encodingPrimaries = Aces2Gamut::Rec2020;
        p.referenceWhiteNits = white;
        return p;
    }

    OutputOperatorParameters sdr() {
        OutputOperatorParameters p;
        p.peakNits = 100.0f;
        p.limitingPrimaries = Aces2Gamut::Rec709;
        p.encodingPrimaries = Aces2Gamut::Rec709;
        return p;
    }

    // Luminance in nits of display-linear RGB (1.0 = 100 nits) in `primaries`.
    float nits(glm::vec3 rgb, const ColourPrimaries& primaries) {
        const glm::mat3 toXyz = aces2RgbToRgb(primaries,
            { { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, 0.0f }, { 1.0f / 3.0f, 1.0f / 3.0f } });
        return (toXyz * rgb).y * 100.0f;
    }

    float hueDistance(float a, float b) {
        const float d = std::fabs(a - b);
        return std::min(d, 360.0f - d);
    }

    void kneeRules() {
        const IridiumNeutralSummary h = IridiumNeutral(hdr(1000.0f)).summary();
        check(h.referenceWhiteNits == 203.0f && h.kneeNits == 203.0f,
            "HDR 1000: knee at the reference white (more than a stop of headroom)");
        const IridiumNeutralSummary s = IridiumNeutral(sdr()).summary();
        check(s.referenceWhiteNits == 100.0f && std::fabs(s.kneeNits - 80.0f) < 1e-3f,
            "SDR: reference white capped at 100, knee 0.8 of it");
        const IridiumNeutralSummary m = IridiumNeutral(hdr(400.0f)).summary();
        check(m.kneeNits > 200.0f && m.kneeNits < 203.0f, "HDR 400: knee just under white");
        for (const float peak : { 100.0f, 250.0f, 460.0f, 1000.0f, 4000.0f, 10000.0f }) {
            const IridiumNeutralSummary x = IridiumNeutral(hdr(peak)).summary();
            check(x.kneeNits < x.peakNits && std::isfinite(x.inputLimit) && x.inputLimit > 1.0f,
                "every peak: knee below peak, finite input limit");
        }
    }

    void toneCurve() {
        const IridiumNeutral op(hdr(1000.0f));
        check(op.toneNits(100.0f) == 100.0f && op.toneNits(203.0f) == 203.0f,
            "tone: identity up to the knee");
        // C1 at the knee: slope 1 on both sides.
        const float e = 0.01f;
        const float below = (op.toneNits(203.0f) - op.toneNits(203.0f - e)) / e;
        const float above = (op.toneNits(203.0f + e) - op.toneNits(203.0f)) / e;
        check(std::fabs(below - 1.0f) < 1e-2f && std::fabs(above - 1.0f) < 1e-2f,
            "tone: slope 1 either side of the knee");
        float previous = 0.0f;
        bool monotonic = true;
        for (float y = 1.0f; y < 1.0e7f; y *= 1.05f) {
            const float t = op.toneNits(y);
            monotonic = monotonic && t >= previous && t < 1000.0f;
            previous = t;
        }
        check(monotonic, "tone: increasing and below the peak");
    }

    void colorimetricNeutralAxis() {
        const IridiumNeutral h(hdr(1000.0f));
        for (const float s : { 0.01f, 0.18f, 0.5f, 1.0f }) {
            const glm::vec3 out = h.evaluate(glm::vec3(s));
            const float y = nits(out, Aces2Gamut::Rec2020);
            check(std::fabs(y - s * 203.0f) <= 0.005f * s * 203.0f + 1e-3f,
                "HDR: grey below the knee shows at scene x reference white");
            const float spread = std::max({ out.x, out.y, out.z }) - std::min({ out.x, out.y, out.z });
            check(spread <= 2e-3f * out.y + 1e-6f, "HDR: grey stays neutral (D65)");
        }
        const IridiumNeutral s(sdr());
        const float half = nits(s.evaluate(glm::vec3(0.5f)), Aces2Gamut::Rec709);
        check(std::fabs(half - 50.0f) < 0.25f, "SDR: 0.5 shows at 50 nits");
        const float white = nits(s.evaluate(glm::vec3(1.0f)), Aces2Gamut::Rec709);
        check(std::fabs(white - 90.0f) < 0.5f, "SDR: scene white rolls to 90 nits");
    }

    // A colour well inside the display gamut and below the knee keeps its JMh.
    void colorimetricColours() {
        const IridiumNeutral h(hdr(1000.0f));
        const glm::mat3 p3ToAp1 = aces2RgbToRgb(Aces2Gamut::P3D65, aces2Ap1Primaries());
        for (const glm::vec3 p3 : { glm::vec3(0.40f, 0.30f, 0.20f), glm::vec3(0.20f, 0.35f, 0.30f),
                 glm::vec3(0.25f, 0.25f, 0.40f) }) {
            const glm::vec3 acesCg = p3ToAp1 * p3;
            const glm::vec3 in = Aces2JMhModel(aces2Ap1Primaries()).toJMh(acesCg * 2.03f);
            const glm::vec3 out = aces2RgbToJMh(h.evaluate(acesCg), Aces2Gamut::Rec2020);
            check(std::fabs(in.x - out.x) < 0.05f && std::fabs(in.y - out.y) < 0.05f &&
                hueDistance(in.z, out.z) < 0.1f, "in-gamut colour below the knee keeps J, M, h");
        }
    }

    // Exposure ramps of saturated colours: luminance never decreases, hue holds.
    void ramps() {
        const std::array<glm::vec3, 6> colours{ glm::vec3(1.0f, 0.02f, 0.02f),
            glm::vec3(0.02f, 1.0f, 0.02f), glm::vec3(0.02f, 0.02f, 1.0f),
            glm::vec3(1.0f, 0.6f, 0.02f), glm::vec3(0.6f, 0.02f, 1.0f),
            glm::vec3(0.8f, 0.55f, 0.45f) };
        OutputOperatorParameters focused = hdr(1000.0f);
        focused.gamutCompressionFocus = 1.0f;
        for (const OutputOperatorParameters& p : { hdr(1000.0f), hdr(460.0f), sdr(), focused }) {
            const IridiumNeutral op(p);
            const float peak = p.peakNits;
            const float white = op.summary().referenceWhiteNits;
            const Aces2JMhModel inputModel(aces2Ap1Primaries());
            for (const glm::vec3 c : colours) {
                float previous = -1.0f;
                bool monotonic = true;
                bool bounded = true;
                float worstHue = 0.0f;
                float worstHueEv = 0.0f;
                for (float ev = -10.0f; ev <= 12.0f; ev += 0.05f) {
                    const glm::vec3 out = op.evaluate(c * std::exp2(ev));
                    // Lightness J is what the operator keeps monotonic (CIE Y may dip
                    // slightly where chroma is compressed at constant J).
                    const float y = aces2RgbToJMh(out, p.encodingPrimaries).x;
                    // The model's hue of a fixed RGB ratio moves with level, so the
                    // reference is the input at this exposure.
                    const float inputHue =
                        inputModel.toJMh(c * std::exp2(ev) * (white / 100.0f)).z;
                    if (y < previous - 1e-3f && monotonic)
                        std::cerr << "  dip: peak " << peak << " colour (" << c.x << ',' << c.y
                                  << ',' << c.z << ") ev " << ev << ' ' << previous << " -> " << y << '\n';
                    monotonic = monotonic && y >= previous - 1e-3f;
                    previous = y;
                    const float maxChannel = std::max({ out.x, out.y, out.z }) * 100.0f;
                    bounded = bounded && out.x >= 0.0f && out.y >= 0.0f && out.z >= 0.0f &&
                        maxChannel <= peak * 1.0005f;
                    // Hue holds while no channel sits at the peak clamp.
                    if (maxChannel < 0.98f * peak && y > 1.0f) {
                        const float d = hueDistance(aces2RgbToJMh(out, p.encodingPrimaries).z, inputHue);
                        if (d > worstHue) { worstHue = d; worstHueEv = ev; }
                    }
                }
                check(monotonic, "exposure ramp: lightness J non-decreasing");
                check(bounded, "exposure ramp: output in [0, peak]");
                check(worstHue < 2.0f, "exposure ramp: hue within 2 degrees of the input");
                if (worstHue >= 2.0f)
                    std::cerr << "  worst hue drift " << worstHue << " at ev " << worstHueEv
                              << ", peak " << peak << " colour (" << c.x << ',' << c.y << ','
                              << c.z << ")\n";
            }
        }
    }

    // Gamut focus 1: in-gamut colours below the knee are unchanged; the AP1 blue edge
    // keeps more chroma than at focus 0 (it trades lightness instead).
    void gamutFocus() {
        OutputOperatorParameters p = sdr();
        const IridiumNeutral flat(p);
        p.gamutCompressionFocus = 1.0f;
        const IridiumNeutral focused(p);
        const glm::vec3 inside = aces2RgbToRgb(Aces2Gamut::Rec709, aces2Ap1Primaries()) *
            glm::vec3(0.30f, 0.25f, 0.20f);
        const glm::vec3 a = flat.evaluate(inside);
        const glm::vec3 b = focused.evaluate(inside);
        check(glm::all(glm::lessThan(glm::abs(a - b), glm::vec3(1e-5f))),
            "focus does not move in-gamut colours");
        glm::vec3 blue(0.0f, 0.0f, 1.0f);
        blue *= 0.18f / 0.0536895f;
        const glm::vec3 jmhFlat = aces2RgbToJMh(flat.evaluate(blue), Aces2Gamut::Rec709);
        const glm::vec3 jmhFocused = aces2RgbToJMh(focused.evaluate(blue), Aces2Gamut::Rec709);
        check(jmhFocused.y > jmhFlat.y && jmhFocused.x < jmhFlat.x,
            "focus 1: AP1 blue keeps more chroma, at lower lightness");
    }

    // The most saturated AP1 colours land inside the display gamut.
    void gamutFit() {
        const IridiumNeutral s(sdr());
        for (const glm::vec3 c : { glm::vec3(0.0f, 0.3f, 0.0f), glm::vec3(0.0f, 0.0f, 0.3f),
                 glm::vec3(0.3f, 0.0f, 0.0f), glm::vec3(0.0f, 0.3f, 0.3f) }) {
            const glm::vec3 out = s.evaluate(c);
            check(out.x >= 0.0f && out.y >= 0.0f && out.z >= 0.0f &&
                out.x <= 1.0f && out.y <= 1.0f && out.z <= 1.0f, "AP1 primary fits Rec.709");
            check(std::max({ out.x, out.y, out.z }) > 0.0f, "AP1 primary is not black");
        }
    }

    void robustness() {
        const IridiumNeutral op(hdr(1000.0f));
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        for (const glm::vec3 c : { glm::vec3(nan), glm::vec3(-1.0f), glm::vec3(inf),
                 glm::vec3(inf, 0.0f, nan), glm::vec3(1.0e30f, 0.0f, 0.0f) }) {
            const glm::vec3 out = op.evaluate(c);
            check(std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z) &&
                std::max({ out.x, out.y, out.z }) <= 10.0f, "hostile input stays finite");
        }
        check(op.evaluate(glm::vec3(0.0f)) == glm::vec3(0.0f), "black is black");
    }

    void factory() {
        check(makeOutputOperator(OutputOperator::IridiumNeutral, sdr())->traits().admissibleAsDefault,
            "factory builds Iridium Neutral");
        const auto aces = makeOutputOperator(OutputOperator::Aces2, sdr());
        const Aces2OutputTransform direct({ 100.0f, Aces2Gamut::Rec709, Aces2Gamut::Rec709 });
        check(aces->evaluate(glm::vec3(0.3f, 0.2f, 0.1f)) == direct.evaluate(glm::vec3(0.3f, 0.2f, 0.1f)),
            "ACES 2 operator = the transform, bit for bit");
        bool threw = false;
        try { (void)makeOutputOperator(OutputOperator::AcesFittedLegacy, sdr()); }
        catch (const std::invalid_argument&) { threw = true; }
        check(threw, "shader-only operators have no CPU operator");
        check(outputOperatorSettingName(OutputOperator::IridiumNeutral) == "neutral",
            "setting name");
        const auto start = std::chrono::steady_clock::now();
        const IridiumNeutral build(hdr(1000.0f));
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        std::cout << "  construction (boundary tables): " << ms << " ms\n";
        // Per-node cost over a shaper lattice (what a LUT bake evaluates), both operators.
        OutputOperatorParameters p = hdr(1000.0f);
        for (const OutputOperator id : { OutputOperator::IridiumNeutral, OutputOperator::Aces2 }) {
            const auto op = makeOutputOperator(id, p);
            const float top = std::log2(op->traits().inputLimit);
            constexpr int n = 48;
            const auto axis = [top](int i) {
                return std::exp2(-10.0f + (top + 10.0f) * static_cast<float>(i) / (n - 1)) -
                    std::exp2(-10.0f);
            };
            float sink = 0.0f;
            const auto t0 = std::chrono::steady_clock::now();
            for (int z = 0; z < n; ++z)
                for (int y = 0; y < n; ++y)
                    for (int x = 0; x < n; ++x) sink += op->evaluate({ axis(x), axis(y), axis(z) }).x;
            const double us = std::chrono::duration<double, std::micro>(
                std::chrono::steady_clock::now() - t0).count() / (n * n * n);
            std::cout << "  " << outputOperatorSettingName(id) << ": " << us
                      << " us per lattice node" << (sink < 0.0f ? "!" : "") << '\n';
        }
    }

} // namespace

int main() {
    try {
        kneeRules();
        toneCurve();
        colorimetricNeutralAxis();
        colorimetricColours();
        ramps();
        gamutFit();
        gamutFocus();
        robustness();
        factory();
    }
    catch (const std::exception& error) {
        std::cerr << "exception: " << error.what() << '\n';
        ++g_failures;
    }
    std::cout << (g_failures == 0 ? "[PASS]" : "[FAIL]")
        << " Iridium Neutral output operator (" << g_failures << " failures)\n";
    return g_failures == 0 ? 0 : 1;
}
