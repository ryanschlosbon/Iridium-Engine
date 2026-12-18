#pragma once

// Iridium Neutral (M9c C4, ADR-0018 decision 3): a minimal-look output operator.
//
//   - Scene 1.0 shows at the reference white (capped at the peak). Under neutral
//     light, colours up to a knee reproduce colorimetrically: their lightness J,
//     colourfulness M and hue h in the ACES 2 JMh model are unchanged, the white
//     adapted from the ACES white to the limiting gamut's (the same corresponding-
//     colour model ACES 2 uses).
//   - Above the knee, lightness rolls off toward the peak: the achromatic-equivalent
//     luminance follows knee + (peak - knee) x / (1 + x), x = (Y - knee) / (peak -
//     knee), which meets the identity with slope 1 at the knee (C1) and never
//     reaches the peak. The knee is the reference white when the peak gives at least
//     a stop of headroom (HDR), and down to 0.8 of it when it gives none (SDR), from
//     one equation for peaks from 100 to 10,000 nits. Colourfulness keeps its ratio
//     to lightness, so compressed highlights do not oversaturate.
//   - Chroma is compressed at constant hue toward the limiting gamut's boundary,
//     starting at a fraction of it (OutputOperatorParameters::gamutCompressionStart),
//     so that the most colourful AP1 colour there lands on the boundary. Colours
//     inside the start are unchanged. The compression meets the identity with slope
//     1 (C1). It runs at constant lightness (gamutCompressionFocus 0), or along a
//     line toward the gamut cusp's lightness (focus 1, the ACES 2 geometry), which
//     keeps more chroma for colours the model rates light, such as AP1-edge blues.
//
//   - M9d D2: the display's black level and the room's surround
//     (OutputOperatorParameters::adaptation, DisplayAdaptation.h) change the toned
//     lightness after the roll-off and before gamut compression. With the default
//     (no black level, dim surround) nothing changes.
//
// Every stage is monotonic along exposure ramps. Boundary tables
// (1-degree hue, 128 lightness steps) are built at construction.

#include "renderer/color/OutputOperator.h"

#include <memory>

namespace Iridium::Color {

    // Plain-data summary for diagnostics and tests.
    struct IridiumNeutralSummary {
        float peakNits = 0.0f;
        float referenceWhiteNits = 0.0f;  // capped at the peak
        float kneeNits = 0.0f;
        float inputLimit = 0.0f;          // ACEScg
        float peakJ = 0.0f;
    };

    class IridiumNeutral final : public IOutputOperator {
    public:
        explicit IridiumNeutral(const OutputOperatorParameters& parameters);

        [[nodiscard]] glm::vec3 evaluate(glm::vec3 acesCg) const noexcept override;
        [[nodiscard]] OutputOperatorTraits traits() const noexcept override;
        [[nodiscard]] IridiumNeutralSummary summary() const noexcept;

        // The achromatic tone curve, nits in to nits out (exposed for tests).
        [[nodiscard]] float toneNits(float nits) const noexcept;

        struct State;

    private:
        std::shared_ptr<const State> m_state;
    };

} // namespace Iridium::Color
