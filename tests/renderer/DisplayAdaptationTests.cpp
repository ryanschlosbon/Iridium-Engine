// M9d D2: display adaptation (renderer/color/DisplayAdaptation.h): the black-level
// lift and the surround contrast change, alone and inside Iridium Neutral and ACES 2.
//
// References:
//   - Report ITU-R BT.2390-8, section 5.4.1: E3 = E2 + b (1 - E2)^4 on the normalised
//     PQ signal, b the normalised PQ value of the display's minimum luminance.
//   - Report ITU-R BT.2390-9, section 6.2: gamma scales by 0.98 ^ log2(surround / 5).
//   - CIECAM02 surround table (also Hellwig 2022): c = 0.525 dark, 0.59 dim,
//     0.69 average; Nc = 0.8, 0.9, 1.0.

#include "renderer/color/Aces2.h"
#include "renderer/color/DisplayAdaptation.h"
#include "renderer/color/IridiumNeutral.h"
#include "renderer/color/OutputOperator.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace {

    using namespace Iridium::Color;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    [[nodiscard]] bool near(double actual, double expected, double tolerance) {
        if (std::abs(actual - expected) <= tolerance) return true;
        std::cerr << "  " << actual << " expected " << expected << " (tolerance "
            << tolerance << ")\n";
        return false;
    }

    [[nodiscard]] DisplayAdaptationSettings surround(Surround value,
        SurroundModel model = SurroundModel::AppearanceModel, float strength = 1.0f) {
        DisplayAdaptationSettings settings;
        settings.surround = value;
        settings.surroundModel = model;
        settings.surroundStrength = strength;
        return settings;
    }

    [[nodiscard]] DisplayAdaptationSettings blackLevel(float nits) {
        DisplayAdaptationSettings settings;
        settings.minimumNits = nits;
        return settings;
    }

    // Luminance in nits of display-linear RGB (1.0 = 100 nits) in `primaries`.
    [[nodiscard]] float nits(glm::vec3 rgb, const ColourPrimaries& primaries) {
        const glm::mat3 toXyz = aces2RgbToRgb(primaries,
            { { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, 0.0f }, { 1.0f / 3.0f, 1.0f / 3.0f } });
        return (toXyz * rgb).y * 100.0f;
    }

    [[nodiscard]] OutputOperatorParameters hdr(float peak) {
        OutputOperatorParameters p;
        p.peakNits = peak;
        p.limitingPrimaries = Aces2Gamut::P3D65;
        p.encodingPrimaries = Aces2Gamut::Rec2020;
        p.gamutCompressionFocus = 1.0f;
        return p;
    }

    [[nodiscard]] OutputOperatorParameters sdr() {
        OutputOperatorParameters p;
        p.peakNits = 100.0f;
        p.gamutCompressionFocus = 1.0f;
        return p;
    }

    [[nodiscard]] bool increasing(const DisplayAdaptation& adaptation, float peak) {
        float previous = -1.0f;
        for (int i = 0; i <= 2000; ++i) {
            // Log-spaced from 1e-4 nits to the peak, plus exact black first.
            const float value = i == 0 ? 0.0f
                : 1.0e-4f * std::pow(peak / 1.0e-4f, static_cast<float>(i) / 2000.0f);
            const float out = adaptation.luminance(value);
            if (!(out > previous)) {
                std::cerr << "  not increasing at " << value << ": " << out << " after "
                    << previous << '\n';
                return false;
            }
            previous = out;
        }
        return true;
    }

    bool testIdentity() {
        CHECK(DisplayAdaptationSettings{}.isIdentity());
        CHECK(makeDisplayAdaptation({}, 1000.0f, 203.0f) == nullptr);
        // Dim at any strength, and any surround at strength 0, are the identity.
        CHECK(surround(Surround::Dim, SurroundModel::Bt2390, 0.7f).isIdentity());
        CHECK(surround(Surround::Dark, SurroundModel::AppearanceModel, 0.0f).isIdentity());
        CHECK(!surround(Surround::Dark).isIdentity());
        CHECK(!surround(Surround::Bright).isIdentity());
        CHECK(!blackLevel(0.05f).isIdentity());
        CHECK(blackLevel(0.0f).isIdentity());
        CHECK(blackLevel(-1.0f).isIdentity());
        return true;
    }

    bool testSurroundContrast() {
        const Aces2JMhModel model(Aces2Gamut::Rec709);
        for (const float peak : { 100.0f, 460.0f, 1000.0f }) {
            const float white = std::min(203.0f, peak);
            for (const SurroundModel kind : { SurroundModel::AppearanceModel,
                    SurroundModel::Bt2390 }) {
                const DisplayAdaptation dark(surround(Surround::Dark, kind), peak, white);
                const DisplayAdaptation bright(surround(Surround::Bright, kind), peak, white);
                for (const DisplayAdaptation* adaptation : { &dark, &bright }) {
                    // The reference white, the peak and black do not move.
                    CHECK(near(adaptation->luminance(white), white, 1.0e-3 * white));
                    CHECK(near(adaptation->luminance(peak), peak, 1.0e-3 * peak));
                    CHECK(adaptation->luminance(0.0f) == 0.0f);
                    CHECK(!adaptation->liftsBlack());
                    CHECK(increasing(*adaptation, peak));
                    // Lightness and luminance are the same function.
                    for (const float value : { 0.5f, 18.0f, 0.6f * peak }) {
                        CHECK(near(model.jToLuminance(adaptation->lightness(
                            model.luminanceToJ(value))), adaptation->luminance(value),
                            2.0e-3 * value));
                    }
                }
                // A dark room needs more contrast (mid-tones go down), a bright room
                // less (mid-tones go up).
                CHECK(dark.luminance(18.0f) < 18.0f);
                CHECK(bright.luminance(18.0f) > 18.0f);
                CHECK(dark.summary().contrastExponent > 1.0f);
                CHECK(bright.summary().contrastExponent < 1.0f);
                // Between the white and the peak the change fades out.
                if (peak > white) {
                    const float between = std::sqrt(white * peak);
                    CHECK(dark.luminance(between) > between);
                    CHECK(dark.luminance(between) < peak);
                    CHECK(bright.luminance(between) < between);
                    CHECK(bright.luminance(between) > white);
                }
            }
        }

        // The exponents themselves.
        const DisplayAdaptation camDark(surround(Surround::Dark), 1000.0f, 203.0f);
        const DisplayAdaptation camBright(surround(Surround::Bright), 1000.0f, 203.0f);
        CHECK(near(camDark.summary().contrastExponent, 0.59 / 0.525, 1.0e-6));
        CHECK(near(camBright.summary().contrastExponent, 0.59 / 0.69, 1.0e-6));
        CHECK(near(camDark.colourfulnessScale(), 0.9 / 0.8, 1.0e-6));
        CHECK(near(camBright.colourfulnessScale(), 0.9 / 1.0, 1.0e-6));
        // Below the white the appearance model is a power law on J.
        const float whiteJ = model.luminanceToJ(203.0f);
        const float j = model.luminanceToJ(10.0f);
        CHECK(near(camDark.lightness(j), whiteJ * std::pow(j / whiteJ, 0.59f / 0.525f),
            1.0e-3));

        const DisplayAdaptation ituDark(surround(Surround::Dark, SurroundModel::Bt2390),
            1000.0f, 203.0f);
        const DisplayAdaptation ituBright(surround(Surround::Bright, SurroundModel::Bt2390),
            1000.0f, 203.0f);
        CHECK(near(ituDark.summary().contrastExponent,
            std::pow(0.98, std::log2(0.5 / 5.0)), 1.0e-6));
        CHECK(near(ituBright.summary().contrastExponent,
            std::pow(0.98, std::log2(80.0 / 5.0)), 1.0e-6));
        CHECK(ituDark.colourfulnessScale() == 1.0f);
        // Below the white BT.2390 is a power law on luminance.
        CHECK(near(ituDark.luminance(10.0f), 203.0 * std::pow(10.0 / 203.0,
            std::pow(0.98, std::log2(0.5 / 5.0))), 1.0e-3));
        // It is the gentler of the two.
        CHECK(std::abs(ituDark.summary().contrastExponent - 1.0f) <
            std::abs(camDark.summary().contrastExponent - 1.0f));
        CHECK(std::abs(ituBright.summary().contrastExponent - 1.0f) <
            std::abs(camBright.summary().contrastExponent - 1.0f));

        // Strength scales the change linearly.
        const DisplayAdaptation half(surround(Surround::Dark, SurroundModel::AppearanceModel,
            0.5f), 1000.0f, 203.0f);
        CHECK(near(half.summary().contrastExponent, 1.0 + 0.5 * (0.59 / 0.525 - 1.0), 1.0e-6));
        CHECK(near(half.colourfulnessScale(), 1.0 + 0.5 * (0.9 / 0.8 - 1.0), 1.0e-6));
        return true;
    }

    bool testBlackLift() {
        for (const float peak : { 100.0f, 460.0f, 1000.0f }) {
            for (const float minimum : { 0.005f, 0.05f, 0.5f, 2.0f }) {
                const DisplayAdaptation lift(blackLevel(minimum), peak, std::min(203.0f, peak));
                const float clamped = std::min(minimum, 0.02f * peak);
                CHECK(lift.liftsBlack());
                CHECK(near(lift.summary().minimumNits, clamped, 1.0e-6));
                // Black shows at the display's minimum; the peak does not move.
                CHECK(near(lift.luminance(0.0f), clamped, 1.0e-3 * clamped));
                CHECK(near(lift.luminance(peak), peak, 1.0e-3 * peak));
                CHECK(increasing(lift, peak));
                // The lift only ever raises, and fades out: under 1% at half the peak
                // for a black level within the report's range.
                CHECK(lift.luminance(1.0f) >= 1.0f);
                if (minimum <= 0.05f) {
                    CHECK(near(lift.luminance(0.5f * peak), 0.5f * peak, 0.005f * peak));
                }
            }
        }
        // The report's formula exactly, while the black level is low enough for it.
        const float peak = 1000.0f;
        const float minimum = 0.05f;
        const DisplayAdaptation lift(blackLevel(minimum), peak, 203.0f);
        CHECK(lift.summary().liftTaperPower == 4.0f);
        const double pqPeak = encodeSt2084FromNits(peak);
        const double b = encodeSt2084FromNits(minimum) / pqPeak;
        for (const double value : { 0.01, 0.1, 1.0, 10.0, 100.0 }) {
            const double e2 = encodeSt2084FromNits(value) / pqPeak;
            const double e3 = e2 + b * std::pow(1.0 - e2, 4.0);
            CHECK(near(lift.luminance(static_cast<float>(value)),
                decodeSt2084ToNits(e3 * pqPeak), 1.0e-4 * value + 1.0e-5));
        }
        // A high black level relaxes the taper so shadows keep at least half their
        // slope (the report's taper would flatten them).
        const DisplayAdaptation high(blackLevel(2.0f), 100.0f, 100.0f);
        CHECK(high.summary().liftTaperPower < 4.0f);
        CHECK(high.summary().liftTaperPower >= 1.0f);
        const double pq100 = encodeSt2084FromNits(100.0);
        const double slope = (encodeSt2084FromNits(high.luminance(0.01f)) -
            encodeSt2084FromNits(high.luminance(0.0f))) / encodeSt2084FromNits(0.01);
        CHECK(slope > 0.45);
        (void)pq100;
        return true;
    }

    // An operator with and without adaptation, on neutral ramps and colours.
    bool checkOperator(OutputOperator id, const OutputOperatorParameters& base) {
        const ColourPrimaries& encoding = base.encodingPrimaries;
        const auto plain = makeOutputOperator(id, base);
        const float whiteNits = nits(plain->evaluate(glm::vec3(1.0f)), encoding);

        // Surround: scene white holds, mid grey moves the right way, ramps stay
        // increasing and within the peak, and hue is kept.
        for (const SurroundModel kind : { SurroundModel::AppearanceModel,
                SurroundModel::Bt2390 }) {
            for (const Surround room : { Surround::Dark, Surround::Bright }) {
                OutputOperatorParameters p = base;
                p.adaptation = surround(room, kind);
                const auto adapted = makeOutputOperator(id, p);
                CHECK(near(nits(adapted->evaluate(glm::vec3(1.0f)), encoding), whiteNits,
                    0.01 * whiteNits));
                const float grey = nits(plain->evaluate(glm::vec3(0.18f)), encoding);
                const float adaptedGrey = nits(adapted->evaluate(glm::vec3(0.18f)), encoding);
                CHECK(room == Surround::Dark ? adaptedGrey < grey : adaptedGrey > grey);
                float previous = -1.0f;
                for (int stop = -40; stop <= 40; ++stop) {
                    const float scene = 0.18f * std::exp2(0.25f * static_cast<float>(stop));
                    const glm::vec3 out = adapted->evaluate(glm::vec3(scene));
                    const float y = nits(out, encoding);
                    CHECK(y >= previous);
                    CHECK(y <= base.peakNits * 1.001f);
                    CHECK(out.x >= 0.0f && out.y >= 0.0f && out.z >= 0.0f);
                    previous = y;
                }
                // Hue of moderately saturated colours, in the limiting gamut's model.
                const glm::mat3 toLimiting = aces2RgbToRgb(encoding, base.limitingPrimaries);
                const glm::vec3 colours[] = { { 0.30f, 0.12f, 0.10f }, { 0.10f, 0.25f, 0.12f },
                    { 0.08f, 0.10f, 0.30f }, { 0.30f, 0.28f, 0.08f } };
                for (const glm::vec3& colour : colours) {
                    const float before = aces2RgbToJMh(toLimiting * plain->evaluate(colour),
                        base.limitingPrimaries).z;
                    const float after = aces2RgbToJMh(toLimiting * adapted->evaluate(colour),
                        base.limitingPrimaries).z;
                    const float distance = std::fabs(before - after);
                    CHECK(std::min(distance, 360.0f - distance) < 1.0f);
                }
            }
        }

        // Black level: scene black shows as a neutral grey at the minimum, the ramp
        // stays increasing, and highlights are unchanged.
        OutputOperatorParameters p = base;
        p.adaptation = blackLevel(0.05f);
        const auto lifted = makeOutputOperator(id, p);
        const glm::vec3 black = lifted->evaluate(glm::vec3(0.0f));
        CHECK(near(nits(black, encoding), 0.05, 0.005));
        const glm::mat3 toLimiting = aces2RgbToRgb(encoding, base.limitingPrimaries);
        const glm::vec3 blackLimiting = toLimiting * black;
        CHECK(near(blackLimiting.x, blackLimiting.y, 1.0e-5) &&
            near(blackLimiting.y, blackLimiting.z, 1.0e-5));
        float previous = -1.0f;
        for (int stop = -80; stop <= 40; ++stop) {
            const float scene = 0.18f * std::exp2(0.25f * static_cast<float>(stop));
            const float y = nits(lifted->evaluate(glm::vec3(scene)), encoding);
            CHECK(y >= previous);
            previous = y;
        }
        const float highlight = nits(plain->evaluate(glm::vec3(4.0f)), encoding);
        CHECK(near(nits(lifted->evaluate(glm::vec3(4.0f)), encoding), highlight,
            0.01 * highlight));
        return true;
    }

    bool testIridiumNeutral() {
        return checkOperator(OutputOperator::IridiumNeutral, hdr(1000.0f)) &&
            checkOperator(OutputOperator::IridiumNeutral, hdr(460.0f)) &&
            checkOperator(OutputOperator::IridiumNeutral, sdr());
    }

    bool testAces2() {
        return checkOperator(OutputOperator::Aces2, hdr(1000.0f)) &&
            checkOperator(OutputOperator::Aces2, hdr(460.0f)) &&
            checkOperator(OutputOperator::Aces2, sdr());
    }

    // Identity settings leave both operators bit-identical to the defaults, and the
    // compatibility operators ignore the settings altogether.
    bool testOffIsAbsent() {
        const glm::vec3 samples[] = { glm::vec3(0.0f), glm::vec3(0.18f), glm::vec3(1.0f),
            { 0.9f, 0.1f, 0.05f }, { 0.02f, 0.4f, 3.0f }, { 12.0f, 9.0f, 0.5f } };
        for (const OutputOperator id : { OutputOperator::IridiumNeutral,
                OutputOperator::Aces2 }) {
            OutputOperatorParameters identity = hdr(1000.0f);
            identity.adaptation = surround(Surround::Dark, SurroundModel::Bt2390, 0.0f);
            const auto plain = makeOutputOperator(id, hdr(1000.0f));
            const auto same = makeOutputOperator(id, identity);
            for (const glm::vec3& sample : samples) {
                CHECK(plain->evaluate(sample) == same->evaluate(sample));
            }
        }
        for (const OutputOperator id : { OutputOperator::AgX,
                OutputOperator::KhronosPbrNeutral }) {
            OutputOperatorParameters adapted = hdr(1000.0f);
            adapted.adaptation = surround(Surround::Bright);
            adapted.adaptation.minimumNits = 0.5f;
            const auto plain = makeOutputOperator(id, hdr(1000.0f));
            const auto ignored = makeOutputOperator(id, adapted);
            for (const glm::vec3& sample : samples) {
                CHECK(plain->evaluate(sample) == ignored->evaluate(sample));
            }
        }
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "identity is never built", testIdentity },
        { "surround contrast", testSurroundContrast },
        { "black-level lift", testBlackLift },
        { "Iridium Neutral", testIridiumNeutral },
        { "ACES 2", testAces2 },
        { "off is absent", testOffIsAbsent },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
