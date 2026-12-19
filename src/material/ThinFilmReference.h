#pragma once

#include "renderer/color/Spectral.h"

#include <algorithm>
#include <cmath>

// M9d D5: the spectral reference for thin-film interference. Reference only: tests
// and evaluation tools include it; the renderer does not.
//
// The exact Airy reflectance of a film on a base, both polarisations, evaluated at
// every nanometre and integrated to ACEScg under the CIE D65 illuminant with the D1
// integrator. It shares the model's description of the media (material/ThinFilm.h):
// non-absorbing, the base given by its normal-incidence reflectance against air.
namespace Iridium::ThinFilmReference {

    // The film's reflectance at one wavelength, unpolarised.
    [[nodiscard]] inline double airyReflectance(double wavelengthNm, double filmIor,
        double thicknessNm, double cosTheta, double baseF0) noexcept {
        const double n2 = (std::max)(filmIor, 1.0);
        const double root = std::sqrt(std::clamp(baseF0, 0.0, 0.9999));
        const double n3 = (1.0 + root) / (1.0 - root);
        const double cos1 = std::clamp(cosTheta, 1.0e-4, 1.0);
        const double sin1Squared = 1.0 - cos1 * cos1;
        const double cos2 = std::sqrt(1.0 - sin1Squared / (n2 * n2));
        const double cos3 = std::sqrt(1.0 - sin1Squared / (n3 * n3));
        const double phase = 2.0 * 3.14159265358979323846 *
            (2.0 * n2 * thicknessNm * cos2) / wavelengthNm;
        const auto one = [phase](double a, double b) {
            const double cross = 2.0 * a * b * std::cos(phase);
            return (a * a + b * b + cross) / (1.0 + a * a * b * b + cross);
        };
        const double s = one((cos1 - n2 * cos2) / (cos1 + n2 * cos2),
            (n2 * cos2 - n3 * cos3) / (n2 * cos2 + n3 * cos3));
        const double p = one((n2 * cos1 - cos2) / (n2 * cos1 + cos2),
            (n3 * cos2 - n2 * cos3) / (n3 * cos2 + n2 * cos3));
        return 0.5 * (s + p);
    }

    // The film's colour in ACEScg (a reflectance: 1 is white).
    [[nodiscard]] inline Color::Vec3 reflectance(double filmIor, double thicknessNm,
        double cosTheta, double baseF0,
        Color::StandardObserver observer = Color::DefaultObserver) {
        return Color::integrateFactorToAcesCg(
            [=](double wavelength) {
                return airyReflectance(wavelength, filmIor, thicknessNm, cosTheta, baseF0);
            }, Color::D65Spectrum{}, observer);
    }

} // namespace Iridium::ThinFilmReference
