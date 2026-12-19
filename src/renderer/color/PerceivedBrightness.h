#pragma once

#include "renderer/color/ColorScience.h"

#include <algorithm>
#include <cmath>

// M9d D7: perceived brightness, the Helmholtz-Kohlrausch effect. A saturated colour
// looks brighter than a grey of the same luminance. The factor here is how much
// brighter: the luminance of the grey that matches, over the colour's own luminance.
//
// The model used by the renderer (and its GLSL twin, assets/shaders/include/
// perceived_brightness.glsl; keep the two in step) is Nayatani (1997), "Simple
// estimation methods for the Helmholtz-Kohlrausch effect", for luminous colours, by
// the variable-achromatic-colour method (the grey is adjusted to match the colour,
// which is the question a brightness factor answers):
//
//     gamma = 0.4462 * (1 + (-0.1340 * q(theta) + 0.0872 * K_Br) * s_uv + 0.3086)^3
//
// in CIE 1976 u'v': s_uv = 13 * distance from the white point, theta the hue angle
// about it, q(theta) the published nine-term series, and K_Br the dependence on the
// adapting luminance, which is 1 at about 64 cd/m2 and is held at 1 here. It depends
// only on chromaticity, so it suits scene-referred colour, which has no white level.
//
// Choices made here, all stated in docs/milestones/M9d-colour-fidelity.md (D7):
//   - The white point is the scene's neutral, ACEScg (1, 1, 1).
//   - The leading constant is 1 / 1.3086^3 (0.44625 rather than the rounded 0.4462),
//     so a neutral colour is exactly 1.
//   - The result is limited to [0.5, 3]. The model was fitted to real lights and
//     pigments; the corners of wide gamuts lie beyond its data.
//   - A strength in [0, 1] is applied as factor^strength.
// Fairchild and Pirrotta (1991) and High, Green and Nussbaum (2023) are implemented
// below for comparison only. Both work in CIELAB, need a white level, and were fitted
// to object colours and to light display colours.
namespace Iridium::Color {

    inline constexpr double PerceivedBrightnessMinimum = 0.5;
    inline constexpr double PerceivedBrightnessMaximum = 3.0;

    // ACEScg (AP1) to CIE XYZ at the ACES white. The shader uses the same numbers.
    inline constexpr Mat3 PerceivedBrightnessAp1ToXyz{ { {
        { { 0.6624541811, 0.1340042065, 0.1561876870 } },
        { { 0.2722287168, 0.6740817658, 0.0536895174 } },
        { { -0.0055746495, 0.0040607335, 1.0103391003 } } } } };

    // Nayatani's q for a hue direction given as its cosine and sine.
    [[nodiscard]] inline double nayataniQ(double c, double s) noexcept {
        const double c2 = c * c - s * s, s2 = 2.0 * s * c;
        const double c3 = c * c2 - s * s2, s3 = s * c2 + c * s2;
        const double c4 = c2 * c2 - s2 * s2, s4 = 2.0 * s2 * c2;
        return -0.01585 - 0.03017 * c - 0.04556 * c2 - 0.02667 * c3 - 0.00295 * c4
            + 0.14592 * s + 0.05084 * s2 - 0.01900 * s3 - 0.00764 * s4;
    }

    // The perceived-brightness factor of a scene-linear ACEScg colour: 1 for a neutral
    // one, above 1 for most saturated ones. Negative components count as zero; black is 1.
    [[nodiscard]] inline double perceivedBrightnessFactor(const Vec3& acesCg) noexcept {
        const Vec3 rgb{ (std::max)(acesCg[0], 0.0), (std::max)(acesCg[1], 0.0),
            (std::max)(acesCg[2], 0.0) };
        const Vec3 xyz = multiply(PerceivedBrightnessAp1ToXyz, rgb);
        const Vec3 white = multiply(PerceivedBrightnessAp1ToXyz, Vec3{ 1.0, 1.0, 1.0 });
        const double denominator = xyz[0] + 15.0 * xyz[1] + 3.0 * xyz[2];
        if (!(denominator > 1.0e-12)) return 1.0;
        const double whiteDenominator = white[0] + 15.0 * white[1] + 3.0 * white[2];
        const double du = 4.0 * xyz[0] / denominator - 4.0 * white[0] / whiteDenominator;
        const double dv = 9.0 * xyz[1] / denominator - 9.0 * white[1] / whiteDenominator;
        const double distance = std::sqrt(du * du + dv * dv);
        if (!(distance > 1.0e-7)) return 1.0;
        const double saturation = 13.0 * distance;
        const double base = 1.3086 +
            (-0.1340 * nayataniQ(du / distance, dv / distance) + 0.0872) * saturation;
        const double ratio = (std::max)(base, 0.0) / 1.3086;
        return std::clamp(ratio * ratio * ratio, PerceivedBrightnessMinimum,
            PerceivedBrightnessMaximum);
    }

    // factor^strength, strength in [0, 1]: 0 is luminance alone.
    [[nodiscard]] inline double perceivedBrightnessFactor(const Vec3& acesCg,
        double strength) noexcept {
        if (!(strength > 0.0)) return 1.0;
        return std::pow(perceivedBrightnessFactor(acesCg), (std::min)(strength, 1.0));
    }

    // ------------------------------------------------- comparison models (CPU only)

    // Fairchild and Pirrotta (1991): the lightness a chromatic object colour appears
    // to have, from its CIELAB lightness, chroma and hue.
    [[nodiscard]] inline double fairchildPirrottaLightness(const Vec3& lab) noexcept {
        const Vec3 lch = labToLch(lab);
        const double hue = (lch[2] - 90.0) * 0.5 * 3.14159265358979323846 / 180.0;
        return lch[0] + (2.5 - 0.025 * lch[0]) *
            (0.116 * std::abs(std::sin(hue)) + 0.085) * lch[1];
    }

    // High, Green and Nussbaum (2023), their fit to display colours (Eq. 5 to 7).
    [[nodiscard]] inline double highGreenNussbaumLightness(const Vec3& lab) noexcept {
        const Vec3 lch = labToLch(lab);
        const double radians = lch[2] * 3.14159265358979323846 / 180.0;
        const double blueYellow = 0.1644 * std::abs(std::sin((radians -
            3.14159265358979323846 / 2.0) * 0.5)) + 0.0603;
        const double red = lch[2] <= 90.0 || lch[2] >= 270.0
            ? 0.1307 * std::abs(std::cos(radians)) + 0.0060 : 0.0;
        return lch[0] + (blueYellow + red) * lch[1];
    }

    // Either CIELAB model as a luminance ratio comparable with the factor above: the
    // luminance of the matching grey over the colour's, for XYZ relative to `whiteXyz`.
    template <typename Lightness>
    [[nodiscard]] double lightnessModelFactor(Lightness&& model, const Vec3& xyz,
        const Vec3& whiteXyz) noexcept {
        const Vec3 lab = xyzToLab(xyz, whiteXyz);
        const double matched = labToXyz({ model(lab), 0.0, 0.0 }, whiteXyz)[1];
        return xyz[1] > 0.0 ? matched / xyz[1] : 1.0;
    }

}
