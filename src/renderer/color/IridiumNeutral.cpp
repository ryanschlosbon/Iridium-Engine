#include "renderer/color/IridiumNeutral.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace Iridium::Color {

    namespace {

        constexpr float ReferenceLuminance = 100.0f;   // model RGB 1.0 = 100 nits
        constexpr int HueSteps = 360;                  // 1-degree columns
        constexpr int LightnessSteps = 128;            // rows over [0, table top]
        constexpr int SearchIterations = 16;   // M to 1/65536 of its bracket

        [[nodiscard]] float clampPeak(float peak) noexcept {
            if (!std::isfinite(peak)) return 100.0f;
            return std::clamp(peak, 100.0f, 10000.0f);
        }

        // M-boundary table over (J, h): the largest M whose colour satisfies `inside`.
        struct BoundaryTable {
            float topJ = 0.0f;
            std::vector<float> m;   // [row * HueSteps + hue]

            template <class Inside>
            void build(float top, Inside&& inside) {
                topJ = top;
                m.assign(static_cast<size_t>(LightnessSteps + 1) * HueSteps, 0.0f);
                for (int row = 1; row <= LightnessSteps; ++row) {
                    const float j = top * static_cast<float>(row) / LightnessSteps;
                    for (int hue = 0; hue < HueSteps; ++hue) {
                        const float h = static_cast<float>(hue);
                        float lo = 0.0f;
                        float hi = 1.0f;
                        while (inside(j, hi, h) && hi < 1.0e5f) {
                            lo = hi;
                            hi *= 2.0f;
                        }
                        for (int i = 0; i < SearchIterations; ++i) {
                            const float mid = 0.5f * (lo + hi);
                            (inside(j, mid, h) ? lo : hi) = mid;
                        }
                        m[static_cast<size_t>(row) * HueSteps + hue] = lo;
                    }
                }
            }

            [[nodiscard]] float lookup(float j, float h) const noexcept {
                if (!(j > 0.0f)) return 0.0f;
                const float row = std::min(j / topJ, 1.0f) * LightnessSteps;
                const int r0 = std::min(static_cast<int>(row), LightnessSteps - 1);
                const float fr = row - static_cast<float>(r0);
                const float hue = h - std::floor(h / 360.0f) * 360.0f;
                const int h0 = std::min(static_cast<int>(hue), HueSteps - 1);
                const int h1 = (h0 + 1) % HueSteps;
                const float fh = hue - static_cast<float>(h0);
                const auto at = [this](int r, int c) {
                    return m[static_cast<size_t>(r) * HueSteps + c];
                };
                const float low = at(r0, h0) + (at(r0, h1) - at(r0, h0)) * fh;
                const float high = at(r0 + 1, h0) + (at(r0 + 1, h1) - at(r0 + 1, h0)) * fh;
                return low + (high - low) * fr;
            }
        };

    } // namespace

    struct IridiumNeutral::State {
        OutputOperatorParameters parameters;
        Aces2JMhModel input{ aces2Ap1Primaries() };
        Aces2JMhModel limit{ Aces2Gamut::Rec709 };
        glm::mat3 limitingToEncoding{ 1.0f };
        float peak = 100.0f;         // nits
        float white = 100.0f;        // nits, capped at the peak
        float knee = 80.0f;          // nits
        float inputLimit = 0.0f;     // ACEScg
        float peakJ = 0.0f;
        float gamutStart = 0.8f;
        float gamutFocus = 0.0f;
        std::array<float, HueSteps> cuspJ{};   // J of the limiting gamut's cusp per hue
        std::array<float, HueSteps> cuspM{};   // its M
        float maximumBoundaryM = 0.0f;         // the largest boundary M in the table
        BoundaryTable gamut;         // limiting gamut, output J in [0, peakJ]
        BoundaryTable reach;         // AP1 (unbounded above), input J
        // M9d D2: black-level lift and surround contrast; null for the identity.
        std::shared_ptr<const DisplayAdaptation> adaptation;
        float colourfulnessScale = 1.0f;
        glm::vec3 black{ 0.0f };     // what scene black shows as (encoding primaries)

        // The cusp (J, M) at a hue, linear between 1-degree columns.
        [[nodiscard]] glm::vec2 cusp(float h) const noexcept {
            const float hue = h - std::floor(h / 360.0f) * 360.0f;
            const int h0 = std::min(static_cast<int>(hue), HueSteps - 1);
            const int h1 = (h0 + 1) % HueSteps;
            const float f = hue - static_cast<float>(h0);
            return { cuspJ[h0] + (cuspJ[h1] - cuspJ[h0]) * f,
                cuspM[h0] + (cuspM[h1] - cuspM[h0]) * f };
        }

        [[nodiscard]] float rollOff(float nits) const noexcept {
            if (nits <= knee) return nits;
            const float range = peak - knee;
            const float x = (nits - knee) / range;
            return knee + range * (x / (1.0f + x));
        }

        [[nodiscard]] float tone(float nits) const noexcept {
            const float rolled = rollOff(nits);
            return adaptation ? adaptation->luminance(rolled) : rolled;
        }
    };

    IridiumNeutral::IridiumNeutral(const OutputOperatorParameters& parameters) {
        auto s = std::make_shared<State>();
        s->parameters = parameters;
        s->limit = Aces2JMhModel(parameters.limitingPrimaries);
        s->limitingToEncoding = aces2RgbToRgb(parameters.limitingPrimaries,
            parameters.encodingPrimaries);
        s->peak = clampPeak(parameters.peakNits);
        const float requestedWhite = std::isfinite(parameters.referenceWhiteNits)
            ? std::clamp(parameters.referenceWhiteNits, 1.0f, 10000.0f) : 203.0f;
        s->white = std::min(requestedWhite, s->peak);
        // Knee: the reference white with at least a stop of headroom, down to 0.8 of
        // it with none: 0.8 + 0.2 log2(peak / white), clamped to [0.8, 1].
        const float headroomStops = std::log2(s->peak / s->white);
        s->knee = s->white * std::clamp(0.8f + 0.2f * headroomStops, 0.8f, 1.0f);
        s->gamutStart = std::isfinite(parameters.gamutCompressionStart)
            ? std::clamp(parameters.gamutCompressionStart, 0.0f, 0.99f) : 0.8f;
        s->gamutFocus = std::isfinite(parameters.gamutCompressionFocus)
            ? std::clamp(parameters.gamutCompressionFocus, 0.0f, 1.0f) : 0.0f;
        // Input clamp: where the shoulder reaches the peak within 1/8192 of its range.
        // Beyond it the LUT clamps each channel, which changes hue, so it sits where
        // scenes rarely reach (SDR about 2^10.7, HDR 1000 about 2^15 in ACEScg).
        const float limitNits = s->knee + 8191.0f * (s->peak - s->knee);
        s->inputLimit = limitNits / s->white;
        s->peakJ = s->limit.luminanceToJ(s->peak);

        const float maximum = s->peak / ReferenceLuminance;
        const Aces2JMhModel& limitModel = s->limit;
        s->gamut.build(s->peakJ, [&limitModel, maximum](float j, float m, float h) {
            const glm::vec3 rgb = limitModel.fromJMh({ j, m, h });
            constexpr float tolerance = 1.0e-5f;
            return rgb.x >= -tolerance && rgb.y >= -tolerance && rgb.z >= -tolerance &&
                rgb.x <= maximum * (1.0f + tolerance) &&
                rgb.y <= maximum * (1.0f + tolerance) &&
                rgb.z <= maximum * (1.0f + tolerance);
        });
        // The cusp (most colourful point) of the limiting gamut per hue.
        for (int hue = 0; hue < HueSteps; ++hue) {
            int best = 0;
            for (int row = 1; row <= LightnessSteps; ++row) {
                if (s->gamut.m[static_cast<size_t>(row) * HueSteps + hue] >
                    s->gamut.m[static_cast<size_t>(best) * HueSteps + hue]) best = row;
            }
            s->cuspJ[hue] = s->peakJ * static_cast<float>(best) / LightnessSteps;
            s->cuspM[hue] = s->gamut.m[static_cast<size_t>(best) * HueSteps + hue];
        }
        s->maximumBoundaryM = *std::max_element(s->gamut.m.begin(), s->gamut.m.end());
        const Aces2JMhModel& inputModel = s->input;
        const float inputTopJ = s->input.luminanceToJ(limitNits);
        s->reach.build(inputTopJ, [&inputModel](float j, float m, float h) {
            const glm::vec3 rgb = inputModel.fromJMh({ j, m, h });
            constexpr float tolerance = 1.0e-5f;
            return rgb.x >= -tolerance && rgb.y >= -tolerance && rgb.z >= -tolerance;
        });
        // The pivot is where scene 1.0 is actually shown: the reference white after
        // the roll-off (the same in HDR; 90 nits in the SDR rendering).
        s->adaptation = makeDisplayAdaptation(parameters.adaptation, s->peak,
            s->rollOff(s->white));
        if (s->adaptation) {
            s->colourfulnessScale = s->adaptation->colourfulnessScale();
            if (s->adaptation->liftsBlack()) {
                const float blackJ = s->limit.luminanceToJ(s->adaptation->luminance(0.0f));
                s->black = glm::max(s->limitingToEncoding *
                    s->limit.fromJMh({ blackJ, 0.0f, 0.0f }), glm::vec3(0.0f));
            }
        }
        m_state = std::move(s);
    }

    glm::vec3 IridiumNeutral::evaluate(glm::vec3 acesCg) const noexcept {
        const State& s = *m_state;
        const auto sanitise = [&s](float v) {
            if (std::isnan(v) || v < 0.0f) return 0.0f;
            return std::min(v, s.inputLimit);
        };
        const glm::vec3 scene{ sanitise(acesCg.x), sanitise(acesCg.y), sanitise(acesCg.z) };
        const glm::vec3 jmh = s.input.toJMh(scene * (s.white / ReferenceLuminance));
        const float j = jmh.x;
        if (!(j > 1.0e-6f)) return s.black;
        const float hue = jmh.z;

        // Lightness: tone the achromatic-equivalent luminance.
        const float jTone = s.input.luminanceToJ(s.tone(s.input.jToLuminance(j)));
        const float ratio = jTone / j;
        // The surround's colourfulness factor is exactly 1 unless it is active.
        const float m = jmh.y * ratio * s.colourfulnessScale;

        // Chroma: compress toward the limiting boundary at constant hue, along a line
        // through the colour. Gamut focus 0: the line is horizontal (constant
        // lightness, ADR-0018's rule). Focus 1: it points at a focus at the gamut
        // cusp's J, a distance beyond the neutral axis (the ACES 2 focus geometry), so
        // compressed colours trade some lightness for chroma, and near-neutral colours
        // barely move. The most colourful AP1 colour here (its reach, scaled like M)
        // lands on the boundary. The boundary is taken 1% inside the table, which
        // absorbs most interpolation overshoot, so the exact correction below rarely
        // runs.
        const auto boundaryAt = [&s, hue](float jLine) {
            return 0.99f * s.gamut.lookup(jLine, hue);
        };
        // The focus sits at (jFocus, -FocusDistance x the cusp's M); the line through it
        // and the colour is J(M) = jTone + slope * (M - m).
        constexpr float FocusDistance = 1.35f;
        const glm::vec2 cusp = s.cusp(hue);
        const float jFocus = jTone + s.gamutFocus * (cusp.x - jTone);
        const float focusM = FocusDistance * std::max(cusp.y, 1.0e-3f);
        const float slope = (jTone - jFocus) / (m + focusM);
        const auto lineJ = [jTone, slope, m](float mLine) { return jTone + slope * (mLine - m); };
        float boundary = 0.0f;
        if (std::fabs(slope) < 1.0e-6f) {
            boundary = boundaryAt(jTone);
        }
        else {
            // Search M where the line meets the boundary; boundary - M changes sign
            // once between the line's in-range start and where it leaves [0, peak J].
            const float mExit = slope > 0.0f ? m + (s.peakJ - jTone) / slope
                : m - jTone / slope;
            float lo = 0.0f;
            float hi = std::clamp(mExit, 0.0f, 1.01f * s.maximumBoundaryM);
            for (int i = 0; i < 20; ++i) {
                const float mid = 0.5f * (lo + hi);
                (boundaryAt(lineJ(mid)) > mid ? lo : hi) = mid;
            }
            boundary = lo;
        }
        float mOut = m;
        const float start = s.gamutStart * boundary;
        if (m > start && boundary > 0.0f) {
            const float reach = s.reach.lookup(j, hue) * ratio * s.colourfulnessScale;
            if (reach <= boundary * 1.0001f) {
                mOut = std::min(m, boundary);
            }
            else {
                // h(d) = k d / (1 + (k - 1) d): h(0) = 0, h'(0) = k (slope 1 in M at
                // the start), h(1) = 1 (reach -> boundary), increasing and concave.
                const float k = (reach - start) / (boundary - start);
                const float d = (m - start) / (reach - start);
                const float compressed = k * d / (1.0f + (k - 1.0f) * d);
                mOut = std::min(start + (boundary - start) * compressed, boundary);
            }
        }
        else if (boundary <= 0.0f) {
            mOut = 0.0f;
        }

        const float maximum = s.peak / ReferenceLuminance;
        // Gamut violation of an RGB: > 0 outside [0, maximum] (per channel, relative to
        // the maximum), <= 0 inside.
        const auto violation = [maximum](glm::vec3 rgb) {
            const float below = -std::min({ rgb.x, rgb.y, rgb.z });
            const float above = std::max({ rgb.x, rgb.y, rgb.z }) - maximum;
            return std::max(below, above) / maximum;
        };
        const float jOut = std::clamp(lineJ(mOut), 0.0f, s.peakJ);
        glm::vec3 limiting = s.limit.fromJMh({ jOut, mOut, hue });
        float vHigh = violation(limiting);
        if (vHigh > 1.0e-5f) {
            // The interpolated boundary overshot the true one here: find the boundary
            // M at this J and h (a per-channel clamp would shift hue and lose
            // lightness). Secant steps on the violation, bracketed by M = 0, which is
            // always inside (J never exceeds the peak's); the overshoot is small, so
            // this converges in a few steps.
            float lo = 0.0f;
            float vLow = violation(s.limit.fromJMh({ jOut, 0.0f, hue }));
            float hi = mOut;
            glm::vec3 best = s.limit.fromJMh({ jOut, 0.0f, hue });
            for (int i = 0; i < 5 && hi - lo > 1.0e-4f * mOut; ++i) {
                const float t = vHigh / (vHigh - vLow);
                const float m = std::clamp(hi - t * (hi - lo), lo + 0.01f * (hi - lo),
                    hi - 0.01f * (hi - lo));
                const glm::vec3 rgb = s.limit.fromJMh({ jOut, m, hue });
                const float v = violation(rgb);
                if (v <= 1.0e-5f) {
                    lo = m;
                    vLow = v;
                    best = rgb;
                }
                else {
                    hi = m;
                    vHigh = v;
                }
            }
            limiting = best;
        }
        const glm::vec3 clamped = glm::clamp(limiting, glm::vec3(0.0f), glm::vec3(maximum));
        return glm::max(s.limitingToEncoding * clamped, glm::vec3(0.0f));
    }

    OutputOperatorTraits IridiumNeutral::traits() const noexcept {
        OutputOperatorTraits t;
        t.minimumPeakNits = 100.0f;
        t.maximumPeakNits = 10000.0f;
        t.hueSpace = "ACES 2 JMh (Hellwig 2022, dim surround)";
        t.perChannel = false;
        t.admissibleAsDefault = true;
        t.inputLimit = m_state->inputLimit;
        return t;
    }

    IridiumNeutralSummary IridiumNeutral::summary() const noexcept {
        const State& s = *m_state;
        return { s.peak, s.white, s.knee, s.inputLimit, s.peakJ };
    }

    float IridiumNeutral::toneNits(float nits) const noexcept {
        return m_state->tone(nits);
    }

} // namespace Iridium::Color
