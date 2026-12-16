#pragma once

// Scene-referred colour grading (M9c C5, ADR-0018 decision 5). A grade is a pure
// colour function of the exposed scene pixel, so it folds into the output LUT bake
// (OutputLutService): grade, then the output operator, with no per-pixel pass.
//
// Order (the interchange set, ACES convention):
//   exposed ACEScg
//   -> white balance: CAT02 von Kries from the light's white (temperature, tint) to
//      the 6504 K reference, in XYZ
//   -> ACEScct (log), where the controls below act, so they behave the same at any
//      exposure
//   -> contrast about mid grey (0.18)
//   -> ASC CDL: (x * slope + offset)^power per channel (negatives clamp to 0 before
//      the power), then saturation with Rec.709 luma weights (ASC's definition)
//   -> lift / gamma / gain: gain * (x + lift * (1 - x)), then ^(1 / gamma), per channel
//   -> back to linear ACEScg
// The default grade is the identity; the bake skips an identity grade entirely, so an
// ungraded table is bit-identical to one made before grading existed.

#include <array>
#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

namespace Iridium::Color {

    struct ColorGrade {
        // The colour of the light to neutralise, as a correlated colour temperature
        // (1,500-20,000 K) and a tint off the Planckian locus (-1 green .. +1 magenta
        // in the image; 1 = 0.02 Duv). 6504 K, 0 changes nothing. Lower temperatures
        // make the image cooler, as in photo editors.
        float temperatureKelvin = 6504.0f;
        float tint = 0.0f;

        // Contrast about mid grey in ACEScct: 1 = unchanged.
        float contrast = 1.0f;

        // ASC CDL, applied in ACEScct.
        glm::vec3 slope{ 1.0f };
        glm::vec3 offset{ 0.0f };
        glm::vec3 power{ 1.0f };
        float saturation = 1.0f;

        // Lift / gamma / gain, applied in ACEScct after the CDL.
        glm::vec3 lift{ 0.0f };
        glm::vec3 gamma{ 1.0f };
        glm::vec3 gain{ 1.0f };

        [[nodiscard]] bool isIdentity() const noexcept;
        friend bool operator==(const ColorGrade&, const ColorGrade&) = default;
    };

    // The grade with every value clamped to its valid range (non-finite values reset
    // to the identity's).
    [[nodiscard]] ColorGrade sanitised(const ColorGrade& grade) noexcept;

    // CIE 1931 xy of a correlated colour temperature with a Duv offset (Planckian locus,
    // Krystek 1985 in CIE 1960 uv; Duv is perpendicular to the locus, positive above it).
    [[nodiscard]] glm::dvec2 planckianXy(double kelvin, double duv) noexcept;

    // M9c C5b: a grade as the output pass evaluates it per pixel (volume and camera
    // grades: they change every frame while the camera crosses a blend, so they are
    // evaluated exactly in the shader instead of baked). Nine RGBA32F texels, a 9 x 1
    // texture read with texelFetch:
    //   0-2: white-balance matrix rows (ACEScg -> ACEScg) in xyz; w = contrast,
    //        saturation, white balance active (1 / 0)
    //   3-8: slope, offset, power, lift, gamma, gain in xyz
    struct GradeShaderParameters {
        static constexpr uint32_t TexelCount = 9;
        std::array<glm::vec4, TexelCount> texels{};
    };

    // A prepared grade (white-balance matrix built once). Immutable and thread-safe;
    // apply() is const and allocation-free (bakes call it from many workers).
    class ColorGradeFunction {
    public:
        explicit ColorGradeFunction(const ColorGrade& grade);

        // Exposed ACEScg in, graded exposed ACEScg out (non-negative).
        [[nodiscard]] glm::vec3 apply(glm::vec3 acesCg) const noexcept;
        [[nodiscard]] const ColorGrade& grade() const noexcept;
        [[nodiscard]] bool isIdentity() const noexcept;
        // The output pass's parameters for this grade.
        [[nodiscard]] GradeShaderParameters shaderParameters() const noexcept;

        struct State;

    private:
        std::shared_ptr<const State> m_state;
    };

    // The output pass's per-pixel grade (output.frag applyVolumeGrade), on the CPU: the
    // same steps as ColorGradeFunction::apply, from the packed parameters.
    [[nodiscard]] glm::vec3 applyGradeShaderParameters(const GradeShaderParameters& p,
        glm::vec3 acesCg) noexcept;

} // namespace Iridium::Color
