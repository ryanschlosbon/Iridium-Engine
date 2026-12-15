#include "renderer/color/CompatibilityOperators.h"

#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>

namespace Iridium::Color {

    namespace {

        constexpr float ReferenceLuminance = 100.0f;   // display-linear 1.0 = 100 nits

        [[nodiscard]] float clampPeak(float peak) noexcept {
            return std::isfinite(peak) ? std::clamp(peak, 100.0f, 10000.0f) : 100.0f;
        }

        // Reference white capped at the peak (SDR therefore shows scene 1.0 at 100).
        [[nodiscard]] float whiteFor(const OutputOperatorParameters& p, float peak) noexcept {
            const float white = std::isfinite(p.referenceWhiteNits)
                ? std::clamp(p.referenceWhiteNits, 1.0f, 10000.0f) : 203.0f;
            return std::min(white, peak);
        }

        [[nodiscard]] glm::vec3 linearSrgbOf(glm::vec3 acesCg) noexcept {
            const Rgb srgb = acesCgToLinearSrgb({ acesCg.x, acesCg.y, acesCg.z });
            return { static_cast<float>(srgb.r), static_cast<float>(srgb.g),
                static_cast<float>(srgb.b) };
        }

        [[nodiscard]] float sanitise(float v, float limit) noexcept {
            if (std::isnan(v)) return 0.0f;
            return std::clamp(v, -limit, limit);
        }

        // --- three.js AgX constants (GLSL mat3: each vec3 is a column) ------------
        const glm::mat3 LinearSrgbToLinearRec2020(
            glm::vec3(0.6274f, 0.0691f, 0.0164f),
            glm::vec3(0.3293f, 0.9195f, 0.0880f),
            glm::vec3(0.0433f, 0.0113f, 0.8956f));
        const glm::mat3 LinearRec2020ToLinearSrgb(
            glm::vec3(1.6605f, -0.1246f, -0.0182f),
            glm::vec3(-0.5876f, 1.1329f, -0.1006f),
            glm::vec3(-0.0728f, -0.0083f, 1.1187f));
        const glm::mat3 AgXInsetMatrix(
            glm::vec3(0.856627153315983f, 0.137318972929847f, 0.11189821299995f),
            glm::vec3(0.0951212405381588f, 0.761241990602591f, 0.0767994186031903f),
            glm::vec3(0.0482516061458583f, 0.101439036467562f, 0.811302368396859f));
        const glm::mat3 AgXOutsetMatrix(
            glm::vec3(1.1271005818144368f, -0.1413297634984383f, -0.14132976349843826f),
            glm::vec3(-0.11060664309660323f, 1.157823702216272f, -0.11060664309660294f),
            glm::vec3(-0.016493938717834573f, -0.016493938717834257f, 1.2519364065950405f));
        constexpr float AgxMinEv = -12.47393f;   // log2(2^-10 x 0.18)
        constexpr float AgxMaxEv = 4.026069f;    // log2(2^6.5 x 0.18)

        [[nodiscard]] float agxContrast(float x) noexcept {
            const float x2 = x * x;
            const float x4 = x2 * x2;
            return 15.5f * x4 * x2 - 40.14f * x4 * x + 31.96f * x4 - 6.868f * x2 * x +
                0.4298f * x2 + 0.1191f * x - 0.00232f;
        }

        // AgX up to the linearised Rec.2020 value (relative: 1.0 = the window top's
        // display white), for a log2 window [AgxMinEv, maximumEv].
        [[nodiscard]] glm::vec3 agxRec2020(glm::vec3 linearSrgb, float maximumEv) noexcept {
            glm::vec3 c = AgXInsetMatrix * (LinearSrgbToLinearRec2020 * linearSrgb);
            for (int i = 0; i < 3; ++i) {
                const float logValue = std::log2(std::max(c[i], 1.0e-10f));
                const float x = std::clamp((logValue - AgxMinEv) / (maximumEv - AgxMinEv),
                    0.0f, 1.0f);
                c[i] = agxContrast(x);
            }
            c = AgXOutsetMatrix * c;
            for (int i = 0; i < 3; ++i) c[i] = std::pow(std::max(c[i], 0.0f), 2.2f);
            return c;
        }

    } // namespace

    // ------------------------------------------------------------------ PBR Neutral

    struct KhronosPbrNeutral::State {
        float peak = 100.0f;
        float white = 100.0f;
        float ceiling = 1.0f;   // peak / white
        float inputLimit = 0.0f;
        glm::mat3 rec709ToEncoding{ 1.0f };
        glm::mat3 rec709ToLimiting{ 1.0f };
        glm::mat3 limitingToEncoding{ 1.0f };
    };

    glm::vec3 KhronosPbrNeutral::reference(glm::vec3 color, float ceiling) noexcept {
        constexpr float Width = 1.0f - (0.8f - 0.04f);   // the reference's d
        constexpr float Desaturation = 0.15f;
        const float startCompression = ceiling - Width;
        const float x = std::min({ color.r, color.g, color.b });
        const float offset = x < 0.08f ? x - 6.25f * x * x : 0.04f;
        color -= offset;
        const float peak = std::max({ color.r, color.g, color.b });
        if (peak < startCompression) return color;
        const float d = Width;
        const float newPeak = ceiling - d * d / (peak + d - startCompression);
        color *= newPeak / peak;
        const float g = 1.0f - 1.0f / (Desaturation * (peak - newPeak) + 1.0f);
        return glm::mix(color, glm::vec3(newPeak), g);
    }

    KhronosPbrNeutral::KhronosPbrNeutral(const OutputOperatorParameters& p) {
        auto s = std::make_shared<State>();
        s->peak = clampPeak(p.peakNits);
        s->white = whiteFor(p, s->peak);
        s->ceiling = s->peak / s->white;
        // Where newPeak is within 1/8192 of the ceiling (the published curve never
        // reaches it): peak >= 8192 d^2 / ceiling - d + start, plus the 0.04 offset.
        constexpr float d = 0.24f;
        s->inputLimit = std::max(8192.0f * d * d / s->ceiling + s->ceiling - 2.0f * d + 0.04f,
            16.0f);
        s->rec709ToLimiting = aces2RgbToRgb(Aces2Gamut::Rec709, p.limitingPrimaries);
        s->limitingToEncoding = aces2RgbToRgb(p.limitingPrimaries, p.encodingPrimaries);
        m_state = std::move(s);
    }

    glm::vec3 KhronosPbrNeutral::evaluate(glm::vec3 acesCg) const noexcept {
        const State& s = *m_state;
        const glm::vec3 scene{ sanitise(acesCg.x, s.inputLimit),
            sanitise(acesCg.y, s.inputLimit), sanitise(acesCg.z, s.inputLimit) };
        // The reference takes non-negative linear Rec.709: wider colours clip there.
        const glm::vec3 rec709 = glm::max(linearSrgbOf(scene), glm::vec3(0.0f));
        const glm::vec3 mapped = reference(rec709, s.ceiling) * (s.white / ReferenceLuminance);
        const float maximum = s.peak / ReferenceLuminance;
        const glm::vec3 limiting = glm::clamp(s.rec709ToLimiting * mapped, glm::vec3(0.0f),
            glm::vec3(maximum));
        return glm::max(s.limitingToEncoding * limiting, glm::vec3(0.0f));
    }

    OutputOperatorTraits KhronosPbrNeutral::traits() const noexcept {
        OutputOperatorTraits t;
        t.minimumPeakNits = 100.0f;
        t.maximumPeakNits = 10000.0f;
        t.hueSpace = "per channel, linear Rec.709 (desaturates toward white)";
        t.perChannel = true;
        t.admissibleAsDefault = false;
        t.inputLimit = m_state->inputLimit;
        return t;
    }

    // ------------------------------------------------------------------ AgX

    struct AgX::State {
        float peak = 100.0f;
        float maximumEv = AgxMaxEv;
        float inputLimit = 0.0f;
        bool sdr = true;   // Rec.709 limiting and encoding: three.js's matrices exactly
        glm::mat3 rec2020ToLimiting{ 1.0f };
        glm::mat3 limitingToEncoding{ 1.0f };
    };

    glm::vec3 AgX::reference(glm::vec3 linearSrgb) noexcept {
        return glm::clamp(LinearRec2020ToLinearSrgb * agxRec2020(linearSrgb, AgxMaxEv),
            glm::vec3(0.0f), glm::vec3(1.0f));
    }

    AgX::AgX(const OutputOperatorParameters& p) {
        auto s = std::make_shared<State>();
        s->peak = clampPeak(p.peakNits);
        const float white = whiteFor(p, s->peak);
        // Keep mid grey at its SDR luminance x white / 100 (and the 10 stops below
        // it): find the window top whose sigmoid at mid grey gives that, with the
        // top's output at the peak. Grey stays grey through inset and outset (their
        // rows sum to 1), so this is a 1D problem on the curve.
        const float ratio = white / s->peak;   // 1 in SDR: the published window
        if (std::fabs(ratio - 1.0f) > 1.0e-6f) {
            const float midLog = std::log2(0.18f);
            const float sdrMid = agxContrast((midLog - AgxMinEv) / (AgxMaxEv - AgxMinEv));
            const float target = sdrMid * std::pow(ratio, 1.0f / 2.2f);
            float lo = 0.0f, hi = 1.0f;   // the curve rises over [0, 1]
            for (int i = 0; i < 40; ++i) {
                const float mid = 0.5f * (lo + hi);
                (agxContrast(mid) < target ? lo : hi) = mid;
            }
            const float xMid = std::max(0.5f * (lo + hi), 1.0e-3f);
            s->maximumEv = AgxMinEv + (midLog - AgxMinEv) / xMid;
        }
        s->inputLimit = std::exp2(s->maximumEv + 0.5f);
        s->sdr = p.limitingPrimaries.red.x == Aces2Gamut::Rec709.red.x &&
            p.limitingPrimaries.green.y == Aces2Gamut::Rec709.green.y &&
            p.encodingPrimaries.red.x == Aces2Gamut::Rec709.red.x;
        s->rec2020ToLimiting = aces2RgbToRgb(Aces2Gamut::Rec2020, p.limitingPrimaries);
        s->limitingToEncoding = aces2RgbToRgb(p.limitingPrimaries, p.encodingPrimaries);
        m_state = std::move(s);
    }

    glm::vec3 AgX::evaluate(glm::vec3 acesCg) const noexcept {
        const State& s = *m_state;
        const glm::vec3 scene{ sanitise(acesCg.x, s.inputLimit),
            sanitise(acesCg.y, s.inputLimit), sanitise(acesCg.z, s.inputLimit) };
        const glm::vec3 rec2020 = agxRec2020(linearSrgbOf(scene), s.maximumEv);
        const float maximum = s.peak / ReferenceLuminance;
        if (s.sdr) {
            // three.js: Rec.2020 -> sRGB, clamp to [0, 1] (1.0 = 100 nits).
            return glm::clamp(LinearRec2020ToLinearSrgb * rec2020, glm::vec3(0.0f),
                glm::vec3(1.0f)) * maximum;
        }
        const glm::vec3 limiting = glm::clamp(s.rec2020ToLimiting * (rec2020 * maximum),
            glm::vec3(0.0f), glm::vec3(maximum));
        return glm::max(s.limitingToEncoding * limiting, glm::vec3(0.0f));
    }

    OutputOperatorTraits AgX::traits() const noexcept {
        OutputOperatorTraits t;
        t.minimumPeakNits = 100.0f;
        t.maximumPeakNits = 10000.0f;
        t.hueSpace = "per channel, Rec.2020 with AgX inset/outset";
        t.perChannel = true;
        t.admissibleAsDefault = false;
        t.inputLimit = m_state->inputLimit;
        return t;
    }

    float AgX::maximumEv() const noexcept {
        return m_state->maximumEv;
    }

} // namespace Iridium::Color
