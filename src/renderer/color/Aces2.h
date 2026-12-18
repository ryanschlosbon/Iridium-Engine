#pragma once

// Engine-owned ACES 2.0 Output Transform (M9c C3, lane L-aces2).
//
// A pure, deterministic CPU implementation of the Academy ACES 2.0 Output
// Transform (Hellwig 2022 JMh model, tonescale, chroma compression, gamut
// compression with cusp/reach tables), parameterised by the display. It is written
// from the Academy reference algorithm (aces-core lib/Lib.Academy.OutputTransform.ctl,
// ACES v2.0.0+2025.04.04) and reproduces the pinned LUTs under assets/color/, which
// were baked with OpenColorIO 2.4.2's built-in (see tools/color/BakeAces2Lut.py).
// Backend-neutral: no GPU, file, or renderer dependency.

#include "renderer/color/DisplayAdaptation.h"

#include <array>
#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

namespace Iridium::Color {

    struct Chromaticity {
        float x = 0.0f;
        float y = 0.0f;
    };

    // CIE 1931 xy chromaticities of three primaries and a white point.
    struct ColourPrimaries {
        Chromaticity red;
        Chromaticity green;
        Chromaticity blue;
        Chromaticity white;
    };

    namespace Aces2Gamut {
        inline constexpr ColourPrimaries Rec709{
            { 0.64f, 0.33f }, { 0.30f, 0.60f }, { 0.15f, 0.06f }, { 0.3127f, 0.3290f } };
        inline constexpr ColourPrimaries P3D65{
            { 0.680f, 0.320f }, { 0.265f, 0.690f }, { 0.150f, 0.060f },
            { 0.3127f, 0.3290f } };
        inline constexpr ColourPrimaries Rec2020{
            { 0.708f, 0.292f }, { 0.170f, 0.797f }, { 0.131f, 0.046f },
            { 0.3127f, 0.3290f } };
        // D60 limiting variants for the ACES "D60 sim" output transforms.
        inline constexpr ColourPrimaries Rec709D60{
            { 0.64f, 0.33f }, { 0.30f, 0.60f }, { 0.15f, 0.06f }, { 0.32168f, 0.33767f } };
        inline constexpr ColourPrimaries P3D60{
            { 0.680f, 0.320f }, { 0.265f, 0.690f }, { 0.150f, 0.060f },
            { 0.32168f, 0.33767f } };
        inline constexpr ColourPrimaries Rec2020D60{
            { 0.708f, 0.292f }, { 0.170f, 0.797f }, { 0.131f, 0.046f },
            { 0.32168f, 0.33767f } };
    } // namespace Aces2Gamut

    // The ACES 2.0 output-transform parameter set (the arguments of the Academy
    // Output.Academy.* transforms and OCIO's ACES2 output built-ins).
    struct Aces2DisplayParameters {
        // Peak display luminance in nits. Valid range [1, 10000]; values outside are
        // clamped and a non-finite value selects 100.
        float peakLuminanceNits = 100.0f;
        // Gamut the rendering is limited to (and its creative white).
        ColourPrimaries limitingPrimaries = Aces2Gamut::Rec709;
        // Primaries of the display encoding (the signal sent to the display).
        ColourPrimaries encodingPrimaries = Aces2Gamut::Rec709;
        // White-point simulation ("D60 sim"): scale so the limiting white fits the
        // encoding gamut. Only meaningful when the limiting and encoding whites differ.
        bool scaleWhite = false;
        // Optional linear scale applied after the limiting-gamut clamp (cinema
        // variants); 1 for every video/HDR transform.
        float linearScale = 1.0f;
        // M9c C3 (owner gate 1): the reference's gamut compression returns M
        // uncompressed where the gamut boundary lies beyond the reach boundary
        // (remapM: gamutM / reachM >= 1), leaving a hard 9-20-code edge where that
        // condition flips (blue-violet at the boundary). By default the engine clamps
        // M to the gamut boundary there instead (continuous). True reproduces the
        // Academy/OCIO behaviour exactly (oracle comparisons, interchange checks).
        bool academyExactGamutEdge = false;
        // M9d D2 (not part of the Academy transform): black-level lift and surround
        // contrast, applied to the tone-scaled lightness before chroma and gamut
        // compression. It pivots on the luminance the tonescale shows scene 1.0 at.
        // The identity (the default) leaves the transform exactly as the reference.
        DisplayAdaptationSettings adaptation{};
    };

    // Display encodings the pinned LUTs store.
    enum class Aces2Encoding : uint8_t {
        // sRGB piecewise EOTF inverse, in OCIO's moncurve form (gamma 2.4, offset
        // 0.055); negative linear values encode to 0.
        SrgbPiecewise,
        // SMPTE ST 2084 with 1.0 linear = 100 nits; sign-mirrored like OCIO so the
        // small negative Rec.2020 values of P3 reds survive.
        St2084Pq,
    };

    // Plain-data summary of the precomputed state, for diagnostics and tests.
    struct Aces2TransformSummary {
        float peakLuminanceNits = 0.0f;
        float forwardLimit = 0.0f;      // input clamp, ACEScg units
        float limitJMax = 0.0f;         // J of the peak luminance
        float midJ = 0.0f;              // J of the tonescale's mid grey
        float focusDistance = 0.0f;
        float lowerHullGammaInverse = 0.0f;
        std::array<int, 2> hueSearchRange{};
    };

    // Immutable, thread-safe ACES 2.0 output transform for one display. Construction
    // builds the reach, hue, cusp and upper-hull-gamma tables (about a millisecond);
    // evaluate() is const, allocation-free and uses no global mutable state, so one
    // instance may be shared across task-system workers. Copies share the tables.
    class Aces2OutputTransform {
    public:
        explicit Aces2OutputTransform(const Aces2DisplayParameters& parameters);

        // ACEScg (AP1, scene-linear) in; display-linear RGB in the encoding primaries
        // out, normalised so 1.0 = 100 nits. This equals the OCIO built-in chain used
        // for the pinned LUTs (ACEScg_to_ACES2065-1, the ACES2065-1_to_CIE-XYZ-D65
        // output built-in, then the display built-in's XYZ-to-encoding matrix) before
        // the transfer function. The input is clamped to [0, forwardLimit] in AP1 (the
        // reference's clamp_AP0_to_AP1); NaN reads as 0 and +Inf as the limit.
        [[nodiscard]] glm::vec3 evaluate(glm::vec3 acesCg) const noexcept;

        // evaluate() followed by the display encoding: the exact value a pinned LUT
        // node stores for this input.
        [[nodiscard]] glm::vec3 evaluateEncoded(glm::vec3 acesCg,
            Aces2Encoding encoding) const noexcept;

        [[nodiscard]] const Aces2DisplayParameters& parameters() const noexcept;
        [[nodiscard]] Aces2TransformSummary summary() const noexcept;

        struct State;

    private:
        std::shared_ptr<const State> m_state;
    };

    // Appearance-model diagnostics (M9c C3, lane L-precision). Pure functions over the
    // transform's own JMh model (Hellwig 2022 as modified for ACES 2: dim surround,
    // L_A = 100, Y_b = 20, the ACES 2 cone primaries); evaluate() does not use them.
    // J, M and h (degrees in [0, 360)) are the model's lightness, colourfulness and hue.
    //
    // The JMh of an ACEScg input as evaluate() sees it before tone and gamut mapping
    // (converted to AP0 and taken through the AP0-white model; the input clamp is not
    // applied, so pass non-negative values). 1.0 = 100 nits.
    [[nodiscard]] glm::vec3 aces2InputJMh(glm::vec3 acesCg) noexcept;
    // The JMh of linear RGB in `primaries` (1.0 = 100 nits) through the model adapted
    // to those primaries' white. With the limiting primaries this is the space in
    // which the output transform holds hue fixed, so it measures a displayed
    // colour's hue the way ACES 2 defines it. Builds the model per call (microseconds).
    [[nodiscard]] glm::vec3 aces2RgbToJMh(glm::vec3 rgb,
        const ColourPrimaries& primaries) noexcept;

    // The ACES 2 JMh appearance model adapted to one set of primaries' white (M9c C4:
    // Iridium Neutral holds hue and lightness in it, so "same hue" means the same thing
    // for both operators). Immutable and thread-safe; copies share the model.
    // RGB is linear in `primaries`, 1.0 = 100 nits. Every model shares the viewing
    // conditions (dim surround, L_A = 100, Y_b = 20), so J of an achromatic colour is
    // the same function of luminance in all of them.
    class Aces2JMhModel {
    public:
        explicit Aces2JMhModel(const ColourPrimaries& primaries);

        // Hue in degrees, [0, 360).
        [[nodiscard]] glm::vec3 toJMh(glm::vec3 rgb) const noexcept;
        [[nodiscard]] glm::vec3 fromJMh(glm::vec3 jmh) const noexcept;
        // Achromatic lightness of a luminance in nits, and its inverse (signed).
        [[nodiscard]] float luminanceToJ(float nits) const noexcept;
        [[nodiscard]] float jToLuminance(float j) const noexcept;

        struct Model;

    private:
        std::shared_ptr<const Model> m_model;
    };

    // Linear RGB conversion between two sets of primaries (no chromatic adaptation:
    // XYZ is shared), as the transform's limiting-to-encoding matrix.
    [[nodiscard]] glm::mat3 aces2RgbToRgb(const ColourPrimaries& from,
        const ColourPrimaries& to) noexcept;
    // ACEScg (AP1) primaries with the ACES white.
    [[nodiscard]] ColourPrimaries aces2Ap1Primaries() noexcept;

    // Display encodings, per channel (1.0 linear = 100 nits).
    [[nodiscard]] float encodeAces2Srgb(float displayLinear) noexcept;
    [[nodiscard]] float encodeAces2Pq(float displayLinear) noexcept;
    [[nodiscard]] glm::vec3 encodeAces2Display(glm::vec3 displayLinear,
        Aces2Encoding encoding) noexcept;

} // namespace Iridium::Color
