#include "renderer/color/DisplayAdaptation.h"

#include "renderer/color/Aces2.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>

namespace Iridium::Color {

    namespace {

        // CIECAM02 surround table, as used by Hellwig 2022 and ACES 2 (which is built
        // on the dim row): exponent c and chromatic induction Nc.
        struct SurroundConstants {
            float c;
            float nc;
        };
        constexpr SurroundConstants DarkSurround{ 0.525f, 0.8f };
        constexpr SurroundConstants DimSurround{ 0.59f, 0.9f };
        constexpr SurroundConstants AverageSurround{ 0.69f, 1.0f };

        // BT.2390-9 section 6.2: gamma scales by mu ^ log2(surround / reference).
        constexpr float Bt2390Mu = 0.98f;
        constexpr float Bt2390ReferenceSurroundNits = 5.0f;
        constexpr float Bt2390DarkSurroundNits = 0.5f;
        constexpr float Bt2390BrightSurroundNits = 80.0f;

        // BT.2390-8 section 5.4.1: E3 = E2 + b (1 - E2)^4 on the normalised PQ signal.
        constexpr double Bt2390TaperPower = 4.0;
        // The report's curves cover black levels up to 0.1 cd/m^2. For a higher black
        // the taper is relaxed so the slope at black never falls below this.
        constexpr double MinimumSlopeAtBlack = 0.5;

        [[nodiscard]] float finiteOr(float value, float fallback) noexcept {
            return std::isfinite(value) ? value : fallback;
        }

    } // namespace

    struct DisplayAdaptation::State {
        Aces2JMhModel model{ Aces2Gamut::Rec709 };
        SurroundModel surroundModel = SurroundModel::AppearanceModel;
        bool contrast = false;
        bool lift = false;
        float exponent = 1.0f;
        float colourfulnessScale = 1.0f;
        // The contrast pivot and where it ends, in the variable it acts on (J for the
        // appearance model, nits for BT.2390).
        float white = 0.0f;
        float logPeakOverWhite = 0.0f;
        float peakNits = 100.0f;
        float minimumNits = 0.0f;
        double pqPeak = 1.0;
        double liftOffset = 0.0;   // b
        double liftPower = Bt2390TaperPower;

        // v' = white * exp(u'), u = ln(v / white). Below the white u' = exponent * u.
        // Above it the exponent returns linearly to 1 at the peak:
        // u' = u * (exponent + (1 - exponent) * u / uPeak), which is increasing for
        // any exponent in (0, 2) and meets the lower branch with the same slope.
        [[nodiscard]] float applyContrast(float value) const noexcept {
            if (!(value > 0.0f)) return value;
            const float u = std::log(value / white);
            if (u <= 0.0f) return white * std::exp(exponent * u);
            if (!(logPeakOverWhite > 0.0f)) return value;
            const float t = std::min(u / logPeakOverWhite, 1.0f);
            return white * std::exp(u * (exponent + (1.0f - exponent) * t));
        }

        [[nodiscard]] float applyLift(float nits) const noexcept {
            const double e = std::clamp(
                encodeSt2084FromNits(static_cast<double>(std::max(nits, 0.0f))) / pqPeak,
                0.0, 1.0);
            const double lifted = e + liftOffset * std::pow(1.0 - e, liftPower);
            return static_cast<float>(decodeSt2084ToNits(lifted * pqPeak));
        }
    };

    DisplayAdaptation::DisplayAdaptation(const DisplayAdaptationSettings& settings,
        float peakNits, float referenceWhiteNits) {
        auto s = std::make_shared<State>();
        s->peakNits = std::clamp(finiteOr(peakNits, 100.0f), 1.0f, 10000.0f);
        const float whiteNits = std::clamp(finiteOr(referenceWhiteNits, s->peakNits),
            1.0f, s->peakNits);
        s->surroundModel = settings.surroundModel;

        const float strength = std::clamp(finiteOr(settings.surroundStrength, 1.0f),
            0.0f, 1.0f);
        if (settings.surround != Surround::Dim && strength > 0.0f) {
            float exponent = 1.0f;
            float colourfulness = 1.0f;
            const bool dark = settings.surround == Surround::Dark;
            if (settings.surroundModel == SurroundModel::AppearanceModel) {
                const SurroundConstants target = dark ? DarkSurround : AverageSurround;
                exponent = DimSurround.c / target.c;
                colourfulness = DimSurround.nc / target.nc;
            }
            else {
                const float surroundNits = dark ? Bt2390DarkSurroundNits
                    : Bt2390BrightSurroundNits;
                exponent = std::pow(Bt2390Mu,
                    std::log2(surroundNits / Bt2390ReferenceSurroundNits));
            }
            s->contrast = true;
            s->exponent = 1.0f + strength * (exponent - 1.0f);
            s->colourfulnessScale = 1.0f + strength * (colourfulness - 1.0f);
            if (settings.surroundModel == SurroundModel::AppearanceModel) {
                s->white = s->model.luminanceToJ(whiteNits);
                s->logPeakOverWhite = std::log(s->model.luminanceToJ(s->peakNits) / s->white);
            }
            else {
                s->white = whiteNits;
                s->logPeakOverWhite = std::log(s->peakNits / whiteNits);
            }
        }

        const float minimum = std::clamp(finiteOr(settings.minimumNits, 0.0f), 0.0f,
            0.02f * s->peakNits);
        if (minimum > 0.0f) {
            s->lift = true;
            s->minimumNits = minimum;
            s->pqPeak = encodeSt2084FromNits(static_cast<double>(s->peakNits));
            s->liftOffset = encodeSt2084FromNits(static_cast<double>(minimum)) / s->pqPeak;
            // Slope at black is 1 - power * offset.
            s->liftPower = std::clamp(MinimumSlopeAtBlack / s->liftOffset, 1.0,
                Bt2390TaperPower);
        }
        m_state = std::move(s);
    }

    float DisplayAdaptation::lightness(float j) const noexcept {
        const State& s = *m_state;
        if (s.contrast && s.surroundModel == SurroundModel::AppearanceModel) {
            const float adapted = s.applyContrast(j);
            if (!s.lift) return adapted;
            return s.model.luminanceToJ(s.applyLift(s.model.jToLuminance(adapted)));
        }
        return s.model.luminanceToJ(luminance(s.model.jToLuminance(j)));
    }

    float DisplayAdaptation::luminance(float nits) const noexcept {
        const State& s = *m_state;
        float value = nits;
        if (s.contrast) {
            value = s.surroundModel == SurroundModel::AppearanceModel
                ? s.model.jToLuminance(s.applyContrast(s.model.luminanceToJ(value)))
                : s.applyContrast(value);
        }
        return s.lift ? s.applyLift(value) : value;
    }

    float DisplayAdaptation::colourfulnessScale() const noexcept {
        return m_state->colourfulnessScale;
    }

    bool DisplayAdaptation::liftsBlack() const noexcept {
        return m_state->lift;
    }

    DisplayAdaptationSummary DisplayAdaptation::summary() const noexcept {
        const State& s = *m_state;
        return { s.minimumNits, s.exponent, s.colourfulnessScale,
            static_cast<float>(s.liftPower) };
    }

    std::shared_ptr<const DisplayAdaptation> makeDisplayAdaptation(
        const DisplayAdaptationSettings& settings, float peakNits,
        float referenceWhiteNits) {
        if (settings.isIdentity()) return nullptr;
        return std::make_shared<DisplayAdaptation>(settings, peakNits, referenceWhiteNits);
    }

} // namespace Iridium::Color
