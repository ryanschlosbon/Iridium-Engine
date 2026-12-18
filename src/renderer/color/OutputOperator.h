#pragma once

// Output operators (M9c C4, ADR-0018 decision 3): one CPU definition per operator that
// maps exposed scene-linear ACEScg to display-linear light for one display. The
// production operators (ACES 2, Iridium Neutral) and the compatibility operators
// (AgX, Khronos PBR Neutral; CompatibilityOperators.h) bake to the output pass's shaper LUT
// (OutputLutService), so the operator chosen does not change the per-pixel cost. The
// legacy fitted curve and the identity clamp stay shader-only (compatibility and
// diagnostics) and have no CPU definition here.

#include "renderer/color/Aces2.h"
#include "renderer/color/DisplayAdaptation.h"
#include "renderer/color/OutputTransformConfig.h"

#include <memory>
#include <string_view>

#include <glm/glm.hpp>

namespace Iridium::Color {

    // The display an operator is built for, plus each operator's own controls.
    struct OutputOperatorParameters {
        // Peak luminance the rendering may reach (100 for the SDR rendering).
        float peakNits = 100.0f;
        // Gamut the rendering is limited to, and the primaries of the signal.
        ColourPrimaries limitingPrimaries = Aces2Gamut::Rec709;
        ColourPrimaries encodingPrimaries = Aces2Gamut::Rec709;

        // ACES 2: see Aces2DisplayParameters::academyExactGamutEdge.
        bool academyExactGamutEdge = false;

        // M9d D2: the display's black level and the room's surround. Iridium Neutral
        // and ACES 2 apply it; AgX and Khronos PBR Neutral ignore it. The identity
        // (the default) leaves every operator exactly as it was.
        DisplayAdaptationSettings adaptation{};

        // Iridium Neutral, AgX and Khronos PBR Neutral: the luminance a scene value
        // of 1.0 shows at (diffuse white; AgX: mid grey scales with it), capped at
        // the peak. 203 nits is the BT.2408 HDR reference white;
        // the SDR rendering (peak 100) therefore shows scene 1.0 at 100 nits.
        float referenceWhiteNits = 203.0f;
        // Iridium Neutral: where gamut compression starts, as a fraction of the
        // distance from neutral to the display's gamut boundary at the colour's
        // lightness and hue. Colours inside it are reproduced unchanged.
        float gamutCompressionStart = 0.8f;
        // Iridium Neutral: the lightness out-of-gamut colours are compressed toward.
        // 0 keeps their lightness (ADR-0018's rule); 1 moves them toward the lightness
        // of the display gamut's cusp at their hue, keeping more chroma (very
        // saturated blues otherwise turn pale, because the model rates them light).
        float gamutCompressionFocus = 0.0f;
    };

    struct OutputOperatorTraits {
        float minimumPeakNits = 100.0f;
        float maximumPeakNits = 10000.0f;
        // The perceptual space hue and lightness are held in.
        std::string_view hueSpace;
        // True when R, G and B are tone mapped independently (never a default).
        bool perChannel = false;
        // Meets every ADR-0018 decision 3 rule; the default is still the owner's choice.
        bool admissibleAsDefault = false;
        // Exposed ACEScg value above which the output no longer changes (per
        // channel): the top of a fitted LUT shaper.
        float inputLimit = 0.0f;
    };

    class IOutputOperator {
    public:
        virtual ~IOutputOperator() = default;

        // Exposed ACEScg (AP1, scene-linear) in; display-linear RGB in the encoding
        // primaries out, 1.0 = 100 nits. Non-negative, at most the peak. Const,
        // allocation-free and thread-safe (bakes evaluate it from many workers).
        [[nodiscard]] virtual glm::vec3 evaluate(glm::vec3 acesCg) const noexcept = 0;
        [[nodiscard]] virtual OutputOperatorTraits traits() const noexcept = 0;
    };

    // Builds a production operator for one display. Throws std::invalid_argument for
    // the shader-only operators (legacy fitted, identity clamp).
    [[nodiscard]] std::shared_ptr<const IOutputOperator> makeOutputOperator(
        OutputOperator id, const OutputOperatorParameters& parameters);

    // True for the operators that bake to the output LUT.
    [[nodiscard]] constexpr bool bakesToOutputLut(OutputOperator id) noexcept {
        return id == OutputOperator::Aces2 || id == OutputOperator::IridiumNeutral ||
            id == OutputOperator::AgX || id == OutputOperator::KhronosPbrNeutral;
    }

    // Stable setting names (CLI values and project settings): aces2, neutral, agx,
    // pbr-neutral, legacy, identity.
    [[nodiscard]] std::string_view outputOperatorSettingName(OutputOperator id) noexcept;

} // namespace Iridium::Color
