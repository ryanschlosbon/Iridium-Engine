#pragma once

// Display adaptation (M9d D2, ADR-0018 decision 7: viewing conditions and calibration).
//
// What an output operator does for the display and the room beyond the peak it is
// already fitted to: a black-level lift and a surround (room brightness) contrast
// change. Both act on the achromatic, tone-mapped lightness, so hue is untouched and
// the operator's own gamut compression still runs afterwards.
//
//   - Surround. The operators are built for a dim room. In a dark room the same image
//     looks flatter and in a bright room more contrasty, so contrast is raised or
//     lowered to compensate. The change pivots on the reference white (which does not
//     move) and fades out toward the peak (which does not move either).
//   - Black level. A display that cannot show less than `minimumNits`, counting the
//     light the room adds to the screen, crushes every shadow below it. The lift
//     moves black to that level and tapers off quickly, so shadow detail stays
//     visible and mid-tones and highlights are unchanged.
//
// The identity (dim surround or strength 0, and a black level of 0) is never built:
// makeDisplayAdaptation returns null and the operator runs exactly as it did before.
// Iridium Neutral and the engine's ACES 2 apply it; AgX, Khronos PBR Neutral and the
// pinned Academy tables do not.

#include <cstdint>
#include <memory>

namespace Iridium::Color {

    enum class Surround : uint8_t {
        Dark,     // lights off
        Dim,      // the reference: what the operators are built for
        Bright,   // a lit room
    };

    // How the surround changes contrast. The owner chooses between them at M9d gate 1.
    enum class SurroundModel : uint8_t {
        // The appearance model's own surround constants (CIECAM02 / Hellwig 2022:
        // exponent c of 0.525 dark, 0.59 dim, 0.69 average; chromatic induction Nc of
        // 0.8, 0.9, 1.0). Lightness J is raised to c_dim / c_surround about the
        // reference white, and colourfulness is scaled by Nc_dim / Nc_surround.
        AppearanceModel,
        // Report ITU-R BT.2390-9 section 6.2: gamma is multiplied by
        // 0.98 ^ log2(surround / 5 cd/m^2), on luminance, about the reference white.
        // Gentler. Dark is taken as 0.5 cd/m^2 and bright as 80 cd/m^2 (a mid-grey
        // wall under 500 lux).
        Bt2390,
    };

    struct DisplayAdaptationSettings {
        // The darkest the display shows, in nits, including room light on the
        // screen. 0 (an OLED in a dark room) applies no lift. Clamped to 2% of peak.
        float minimumNits = 0.0f;
        Surround surround = Surround::Dim;
        // 0 to 1: how much of the model's change is applied.
        float surroundStrength = 1.0f;
        SurroundModel surroundModel = SurroundModel::AppearanceModel;

        [[nodiscard]] bool isIdentity() const noexcept {
            const bool lift = minimumNits > 0.0f;
            const bool contrast = surround != Surround::Dim && surroundStrength > 0.0f;
            return !lift && !contrast;
        }

        friend bool operator==(const DisplayAdaptationSettings&,
            const DisplayAdaptationSettings&) = default;
    };

    // Plain-data summary for diagnostics and tests.
    struct DisplayAdaptationSummary {
        float minimumNits = 0.0f;        // after clamping
        float contrastExponent = 1.0f;   // on J (appearance model) or luminance (BT.2390)
        float colourfulnessScale = 1.0f;
        float liftTaperPower = 4.0f;     // BT.2390's 4, lower for a high black level
    };

    // Immutable and thread-safe; copies share the state.
    class DisplayAdaptation {
    public:
        // `referenceWhiteNits` is the luminance the operator shows scene 1.0 at (capped
        // at the peak by the caller or here).
        DisplayAdaptation(const DisplayAdaptationSettings& settings, float peakNits,
            float referenceWhiteNits);

        // Tone-mapped achromatic lightness in, displayed lightness out. J is the
        // ACES 2 JMh lightness, which is the same function of luminance in every
        // Aces2JMhModel. Increasing; the peak maps to itself.
        [[nodiscard]] float lightness(float j) const noexcept;
        // The same in nits.
        [[nodiscard]] float luminance(float nits) const noexcept;
        // Factor on colourfulness M after lightness has been adapted (and M scaled
        // with it). 1 unless the appearance-model surround is active.
        [[nodiscard]] float colourfulnessScale() const noexcept;
        // True when black is lifted: scene black then shows at `luminance(0)`.
        [[nodiscard]] bool liftsBlack() const noexcept;
        [[nodiscard]] DisplayAdaptationSummary summary() const noexcept;

        struct State;

    private:
        std::shared_ptr<const State> m_state;
    };

    // Null for identity settings.
    [[nodiscard]] std::shared_ptr<const DisplayAdaptation> makeDisplayAdaptation(
        const DisplayAdaptationSettings& settings, float peakNits,
        float referenceWhiteNits);

} // namespace Iridium::Color
