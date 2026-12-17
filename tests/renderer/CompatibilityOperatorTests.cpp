// Compatibility output operators (M9c C4): AgX and Khronos PBR Neutral. In SDR each
// equals its published reference on linear Rec.709 input (through the engine's
// ACEScg conversion); the HDR extensions keep their stated anchors, stay monotonic
// and never exceed the peak.

#include "renderer/color/CompatibilityOperators.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>

namespace {

    using namespace Iridium::Color;

    int g_failures = 0;

    void check(bool condition, const char* what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++g_failures;
        }
    }

    OutputOperatorParameters sdr() { return {}; }

    OutputOperatorParameters hdr(float peak) {
        OutputOperatorParameters p;
        p.peakNits = peak;
        p.limitingPrimaries = Aces2Gamut::P3D65;
        p.encodingPrimaries = Aces2Gamut::Rec2020;
        p.referenceWhiteNits = 203.0f;
        return p;
    }

    glm::vec3 acesCgOf(glm::vec3 linearSrgb) {
        const Rgb a = linearSrgbToAcesCg({ linearSrgb.x, linearSrgb.y, linearSrgb.z });
        return { static_cast<float>(a.r), static_cast<float>(a.g), static_cast<float>(a.b) };
    }

    float maxDifference(glm::vec3 a, glm::vec3 b) {
        const glm::vec3 d = glm::abs(a - b);
        return std::max({ d.x, d.y, d.z });
    }

    float luminanceRec2020(glm::vec3 rgb) {
        return 100.0f * (0.2627f * rgb.x + 0.6780f * rgb.y + 0.0593f * rgb.z);
    }

    const std::array<glm::vec3, 8> Samples{ glm::vec3(0.0f), glm::vec3(0.02f, 0.05f, 0.01f),
        glm::vec3(0.18f), glm::vec3(0.5f, 0.3f, 0.1f), glm::vec3(0.9f, 0.85f, 0.8f),
        glm::vec3(2.0f, 0.4f, 0.1f), glm::vec3(0.1f, 0.3f, 6.0f), glm::vec3(40.0f, 30.0f, 20.0f) };

    void pbrNeutralMatchesReference() {
        const KhronosPbrNeutral op(sdr());
        float worst = 0.0f;
        for (const glm::vec3 c : Samples)
            worst = std::max(worst, maxDifference(op.evaluate(acesCgOf(c)),
                KhronosPbrNeutral::reference(c)));
        check(worst < 2e-5f, "PBR Neutral SDR = the Khronos reference");
        // Published anchors: 1:1 (less the 0.04 offset) below the start of compression.
        check(std::fabs(KhronosPbrNeutral::reference(glm::vec3(0.5f)).x - 0.46f) < 1e-6f,
            "PBR Neutral: grey 0.5 -> 0.46");
        check(!op.traits().admissibleAsDefault && op.traits().perChannel,
            "PBR Neutral is a per-channel compatibility operator");
    }

    void agxMatchesReference() {
        const AgX op(sdr());
        check(op.maximumEv() == 4.026069f, "AgX SDR keeps the published log2 window");
        float worst = 0.0f;
        for (const glm::vec3 c : Samples)
            worst = std::max(worst, maxDifference(op.evaluate(acesCgOf(c)), AgX::reference(c)));
        check(worst < 2e-5f, "AgX SDR = three.js AgXToneMapping");
        check(!op.traits().admissibleAsDefault && op.traits().perChannel,
            "AgX is a per-channel compatibility operator");
    }

    // The published function is monotonic in luminance on the saturated ramps.
    void pbrNeutralReferenceMonotonic() {
        float worst = 0.0f;
        for (const glm::vec3 base : { glm::vec3(1.0f, 0.1f, 0.02f), glm::vec3(0.05f, 0.2f, 1.0f) }) {
            float previous = -1.0f;
            for (float ev = -10.0f; ev <= 14.0f; ev += 0.1f) {
                const glm::vec3 out = KhronosPbrNeutral::reference(base * std::exp2(ev));
                const float y = 0.2126f * out.x + 0.7152f * out.y + 0.0722f * out.z;
                worst = std::max(worst, previous - y);
                previous = y;
            }
        }
        check(worst <= 1e-6f, "published PBR Neutral: luminance non-decreasing on ramps");
    }

    void hdrExtensions() {
        for (const float peak : { 460.0f, 1000.0f, 4000.0f }) {
            const KhronosPbrNeutral pbr(hdr(peak));
            const AgX agx(hdr(peak));
            // PBR Neutral: scene 1.0 at the reference white, less the offset.
            const float pbrWhite = luminanceRec2020(pbr.evaluate(glm::vec3(1.0f)));
            check(std::fabs(pbrWhite - 0.96f * 203.0f) < 1.0f,
                "PBR Neutral HDR: scene 1.0 at the reference white");
            // AgX: mid grey at its SDR luminance x 2.03.
            const float sdrMid = 100.0f * AgX::reference(glm::vec3(0.18f)).y;
            const float hdrMid = luminanceRec2020(agx.evaluate(glm::vec3(0.18f)));
            check(std::fabs(hdrMid - sdrMid * 2.03f) < 0.01f * sdrMid * 2.03f,
                "AgX HDR: mid grey at SDR x reference white / 100");
            check(agx.maximumEv() > 4.026069f, "AgX HDR: a wider highlight window");
            for (const IOutputOperator* op : { static_cast<const IOutputOperator*>(&pbr),
                     static_cast<const IOutputOperator*>(&agx) }) {
                for (const glm::vec3 base : { glm::vec3(1.0f), glm::vec3(1.0f, 0.1f, 0.02f),
                         glm::vec3(0.05f, 0.2f, 1.0f) }) {
                    float previous = -1.0f;
                    bool monotonic = true, bounded = true;
                    for (float ev = -10.0f; ev <= 14.0f; ev += 0.1f) {
                        const glm::vec3 out = op->evaluate(base * std::exp2(ev));
                        const float y = luminanceRec2020(out);
                        // Beyond PBR Neutral's input limit (+6.8 stops over white at
                        // 1000 nits) each ACEScg channel clamps, as in every LUT
                        // operator; with ACEScg -> Rec.709's negative terms that can
                        // lower Rec.709 luminance a hair (<= 0.04% of the peak here).
                        // The published curve itself is monotonic on these ramps
                        // (pbrNeutralReferenceMonotonic).
                        const float tolerance = op == &agx ? 1e-3f : 1e-3f * peak;
                        monotonic = monotonic && y >= previous - tolerance;
                        previous = y;
                        bounded = bounded && std::min({ out.x, out.y, out.z }) >= 0.0f &&
                            std::max({ out.x, out.y, out.z }) * 100.0f <= peak * 1.0005f;
                    }
                    check(monotonic, "HDR exposure ramp: luminance non-decreasing");
                    check(bounded, "HDR exposure ramp: output in [0, peak]");
                }
            }
        }
    }

    void robustness() {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        for (const OutputOperatorParameters& p : { sdr(), hdr(1000.0f) }) {
            const AgX agx(p);
            const KhronosPbrNeutral pbr(p);
            for (const glm::vec3 c : { glm::vec3(nan), glm::vec3(-1.0f), glm::vec3(inf),
                     glm::vec3(inf, 0.0f, nan) }) {
                for (const glm::vec3 out : { agx.evaluate(c), pbr.evaluate(c) })
                    check(std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z),
                        "hostile input stays finite");
            }
        }
    }

} // namespace

int main() {
    try {
        pbrNeutralMatchesReference();
        agxMatchesReference();
        pbrNeutralReferenceMonotonic();
        hdrExtensions();
        robustness();
    }
    catch (const std::exception& error) {
        std::cerr << "exception: " << error.what() << '\n';
        ++g_failures;
    }
    std::cout << (g_failures == 0 ? "[PASS]" : "[FAIL]")
        << " compatibility output operators (" << g_failures << " failures)\n";
    return g_failures == 0 ? 0 : 1;
}
