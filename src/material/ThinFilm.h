#pragma once

#include "material/ThinFilmSensitivityData.h"
#include "renderer/color/Spectral.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

// M9d D5: spectral thin-film interference. The CPU twin of
// assets/shaders/include/thin_film.glsl; keep the two in step.
//
// A film of index n2 and thickness d lies on a base, seen from air. Light reflected
// at the top of the film interferes with light reflected at the base, and the
// result depends on wavelength through the optical path difference
//
//     D = 2 * n2 * d * cos(theta2)                 (theta2: the angle inside the film)
//
// For one polarisation, with amplitude reflection coefficients a (air to film) and
// b (film to base), the film's reflectance is the Airy formula. Written as a series
// in the phase 2 pi D / lambda it is exact:
//
//     R = C0 + 2 * sum_m C_m * cos(2 pi m D / lambda)
//     C0  = 1 - T / (1 - p^2)          p = a * b,  T = (1 - a^2) * (1 - b^2)
//     C_m = -T * (-p)^m / (1 - p^2)
//
// The colour is then C0 + 2 * sum_m C_m * W(m * D), with W the eye's response to a
// cosine reflectance (thin-film data, fitted to the CIE tables). The two
// polarisations are averaged. Following Belcour and Barla (2017), the first terms are
// summed exactly. The remaining terms matter only where p is large (toward grazing
// over a strongly reflecting base); they are summed in closed form, per Gaussian of
// the response, as a geometric series that keeps their oscillation.
//
// Modelling choices, shared with the spectral reference the model is measured against
// (material/ThinFilmReference.h):
//   - The coefficients a and b are the exact Fresnel coefficients of non-absorbing
//     media, so their signs carry the half-wave phase changes.
//   - The base is described by its normal-incidence reflectance F0 (against air), as
//     everywhere else in the material model. Its index is the real index with that
//     reflectance, per colour channel. A metal is therefore treated as a very dense
//     dielectric: its reflectance is right at normal incidence, and its own phase
//     change on reflection is not modelled.
//   - Zero thickness is exactly the bare base, so no fade is needed for thin films.
namespace Iridium {

    // The number of series terms summed exactly. The rest are summed in closed form.
    inline constexpr int ThinFilmOrders = 2;

    // The eye's response W, in ACEScg, to a reflectance cos(2 pi D / lambda), for an
    // optical path difference D in nanometres. W(0) is white. thinFilmReflectance
    // evaluates the same Gaussians inline, with the series folded in.
    [[nodiscard]] inline glm::vec3 thinFilmSensitivity(float pathNm,
        Color::StandardObserver observer) noexcept {
        const auto& gaussians = observer == Color::StandardObserver::Cie2015TwoDegree
            ? ThinFilmData::Cie2015 : ThinFilmData::Cie1931;
        glm::vec3 result(0.0f);
        for (const ThinFilmData::Gaussian& gaussian : gaussians) {
            result += glm::vec3(static_cast<float>(gaussian.weight[0]),
                static_cast<float>(gaussian.weight[1]), static_cast<float>(gaussian.weight[2])) *
                (std::exp(-static_cast<float>(gaussian.decay) * pathNm * pathNm) *
                 std::cos(6.28318530718f * static_cast<float>(gaussian.centre) * pathNm));
        }
        return result;
    }

    // The real index of refraction with normal-incidence reflectance `f0` against air.
    [[nodiscard]] inline glm::vec3 thinFilmBaseIor(glm::vec3 f0) noexcept {
        const glm::vec3 root = glm::sqrt(glm::clamp(f0, glm::vec3(0.0f), glm::vec3(0.9999f)));
        return (glm::vec3(1.0f) + root) / (glm::vec3(1.0f) - root);
    }

    // sum over m >= 1 of q^m * W_i(m D), for one Gaussian of the response: the first
    // `orders` terms exactly, the rest as a geometric series that keeps their
    // oscillation and fades by a constant ratio. `cosines[m]` is cos(m * phase) and
    // `fades[m]` the Gaussian's fade at m * D, for m up to orders + 2. Exact at zero
    // thickness, where no term fades.
    [[nodiscard]] inline glm::vec3 thinFilmSeries(glm::vec3 q, const float* cosines,
        const float* fades, int orders) noexcept {
        glm::vec3 sum(0.0f);
        glm::vec3 power(1.0f);
        for (int order = 1; order <= orders; ++order) {
            power *= q;
            sum += power * (fades[order] * cosines[order]);
        }
        power *= q;
        // Each later term is the one before times q, turned by the phase, and faded
        // by the ratio the fade has between the first two terms left out.
        const glm::vec3 ratio = q * (fades[orders + 2] / (std::max)(fades[orders + 1], 1.0e-30f));
        const glm::vec3 denominator = glm::max(
            glm::vec3(1.0f) - 2.0f * ratio * cosines[1] + ratio * ratio, glm::vec3(1.0e-4f));
        return sum + fades[orders + 1] * power *
            (glm::vec3(cosines[orders + 1]) - ratio * cosines[orders]) / denominator;
    }

    // The reflectance, in ACEScg, of a film of index `filmIor` and thickness
    // `thicknessNm` over a base of reflectance `baseF0`, seen from air at `cosTheta`.
    [[nodiscard]] inline glm::vec3 thinFilmReflectance(float filmIor, float thicknessNm,
        float cosTheta, glm::vec3 baseF0, Color::StandardObserver observer,
        int orders = ThinFilmOrders) noexcept {
        constexpr int MaximumOrders = 8;
        orders = std::clamp(orders, 1, MaximumOrders);
        const float n2 = (std::max)(filmIor, 1.0f);
        const float cos1 = std::clamp(cosTheta, 1.0e-4f, 1.0f);
        const float sin1Squared = 1.0f - cos1 * cos1;
        const float cos2 = std::sqrt(1.0f - sin1Squared / (n2 * n2));
        const glm::vec3 n3 = thinFilmBaseIor(baseF0);
        const glm::vec3 cos3 = glm::sqrt(glm::vec3(1.0f) - sin1Squared / (n3 * n3));

        // Air to film, then film to base: s (perpendicular), then p (parallel).
        const float aS = (cos1 - n2 * cos2) / (cos1 + n2 * cos2);
        const float aP = (n2 * cos1 - cos2) / (n2 * cos1 + cos2);
        const glm::vec3 bS = (n2 * cos2 - n3 * cos3) / (n2 * cos2 + n3 * cos3);
        const glm::vec3 bP = (n3 * cos2 - n2 * cos3) / (n3 * cos2 + n2 * cos3);

        // q = -p, and T / (1 - p^2), per polarisation.
        const glm::vec3 qS = -aS * bS;
        const glm::vec3 qP = -aP * bP;
        const glm::vec3 scaleS = (1.0f - aS * aS) * (glm::vec3(1.0f) - bS * bS) /
            glm::max(glm::vec3(1.0f) - qS * qS, glm::vec3(1.0e-6f));
        const glm::vec3 scaleP = (1.0f - aP * aP) * (glm::vec3(1.0f) - bP * bP) /
            glm::max(glm::vec3(1.0f) - qP * qP, glm::vec3(1.0e-6f));

        const float path = 2.0f * n2 * (std::max)(thicknessNm, 0.0f) * cos2;
        const auto& gaussians = observer == Color::StandardObserver::Cie2015TwoDegree
            ? ThinFilmData::Cie2015 : ThinFilmData::Cie1931;
        // C0, then 2 * C_m * W(m D) summed per Gaussian, averaged over polarisation.
        glm::vec3 result = glm::vec3(1.0f) - 0.5f * (scaleS + scaleP);
        for (const ThinFilmData::Gaussian& gaussian : gaussians) {
            const float phase = 6.28318530718f * static_cast<float>(gaussian.centre) * path;
            const float fade = std::exp(-static_cast<float>(gaussian.decay) * path * path);
            float cosines[MaximumOrders + 3];
            float fades[MaximumOrders + 3];
            cosines[0] = 1.0f;
            cosines[1] = std::cos(phase);
            fades[0] = 1.0f;
            fades[1] = fade;
            // fade^(order^2), from the previous one: order^2 - (order - 1)^2 is the
            // next odd number, so the factor grows by fade^2 each step.
            const float fadeSquared = fade * fade;
            float oddPower = fade;
            for (int order = 2; order <= orders + 2; ++order) {
                cosines[order] = 2.0f * cosines[1] * cosines[order - 1] - cosines[order - 2];
                oddPower *= fadeSquared;
                fades[order] = fades[order - 1] * oddPower;
            }
            const glm::vec3 weight(static_cast<float>(gaussian.weight[0]),
                static_cast<float>(gaussian.weight[1]), static_cast<float>(gaussian.weight[2]));
            result -= weight * (scaleS * thinFilmSeries(qS, cosines, fades, orders) +
                scaleP * thinFilmSeries(qP, cosines, fades, orders));
        }
        return glm::clamp(result, glm::vec3(0.0f), glm::vec3(1.0f));
    }

    // The F0 that the Schlick curve to `f90` needs to pass through `reflectance` at
    // `cosTheta`: how a reflectance at the view angle enters the specular lobe.
    [[nodiscard]] inline glm::vec3 thinFilmSchlickF0(glm::vec3 reflectance, glm::vec3 f90,
        float cosTheta) noexcept {
        const float x = 1.0f - std::clamp(cosTheta, 0.0f, 1.0f);
        const float x2 = x * x;
        // Capped so the inversion stays stable toward grazing, where every surface
        // tends to f90 whatever its F0.
        const float weight = (std::min)(x2 * x2 * x, 0.9f);
        return glm::clamp((reflectance - f90 * weight) / (1.0f - weight),
            glm::vec3(0.0f), glm::vec3(1.0f));
    }

} // namespace Iridium
