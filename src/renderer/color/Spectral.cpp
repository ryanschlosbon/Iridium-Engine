#include "renderer/color/Spectral.h"

#include "renderer/color/cie/CieTables.h"

#include <algorithm>
#include <cmath>

namespace Iridium::Color {

    namespace {

        const ObserverTable Cie1931Table{ Cie::kXyz1931TwoDegreeFirstNm,
            std::span<const double[3]>(Cie::kXyz1931TwoDegree) };
        const ObserverTable Cie2015Table{ Cie::kCfb2015TwoDegreeFirstNm,
            std::span<const double[3]>(Cie::kCfb2015TwoDegree) };

        [[nodiscard]] Vec3 scaledToUnitY(const Vec3& xyz) noexcept {
            if (!(xyz[1] > 0.0)) return {};
            return { xyz[0] / xyz[1], 1.0, xyz[2] / xyz[1] };
        }

        [[nodiscard]] Mat3 buildObserverToCie1931(StandardObserver observer) noexcept {
            if (observer == StandardObserver::Cie1931TwoDegree) return identityMatrix();
            return chromaticAdaptationMatrix(d65SpectrumWhiteXyz(observer),
                d65SpectrumWhiteXyz(StandardObserver::Cie1931TwoDegree),
                AdaptationMethod::Bradford);
        }

        [[nodiscard]] Mat3 buildLightXyzToAcesCg(StandardObserver observer) noexcept {
            return multiply(xyzToAcesCgMatrix(xyToXyz(Whites::D65)),
                observerToCie1931Matrix(observer));
        }

    } // namespace

    const ObserverTable& observerTable(StandardObserver observer) noexcept {
        return observer == StandardObserver::Cie2015TwoDegree ? Cie2015Table : Cie1931Table;
    }

    Vec3 colorMatching(StandardObserver observer, double wavelengthNm) noexcept {
        const ObserverTable& table = observerTable(observer);
        const double position = wavelengthNm - static_cast<double>(table.firstNm);
        const double last = static_cast<double>(table.samples.size() - 1);
        // The negated comparison also rejects NaN.
        if (!(position >= 0.0) || position > last) return {};
        const std::size_t index = static_cast<std::size_t>(position);
        const double fraction = position - static_cast<double>(index);
        const double* low = table.samples[index];
        // `position <= last` means a non-zero fraction always has a next row.
        if (fraction == 0.0) return { low[0], low[1], low[2] };
        const double* high = table.samples[index + 1];
        return { low[0] + (high[0] - low[0]) * fraction,
            low[1] + (high[1] - low[1]) * fraction,
            low[2] + (high[2] - low[2]) * fraction };
    }

    double planckSpectralRadiance(double wavelengthNm, double kelvin) noexcept {
        if (!(wavelengthNm > 0.0) || !(kelvin > 0.0) || !std::isfinite(wavelengthNm) ||
            !std::isfinite(kelvin)) {
            return 0.0;
        }
        const double metres = wavelengthNm * 1.0e-9;
        // expm1 keeps precision at long wavelengths and high temperatures, and
        // overflows to infinity (radiance 0) at the cold, short end.
        const double denominator =
            std::expm1(Physics::SecondRadiationConstant / (metres * kelvin));
        const double metres5 = metres * metres * metres * metres * metres;
        // Per metre of wavelength, then per nanometre.
        return Physics::FirstRadiationConstantForRadiance / (metres5 * denominator) * 1.0e-9;
    }

    double standardIlluminantD65(double wavelengthNm) noexcept {
        const double position =
            wavelengthNm - static_cast<double>(Cie::kStandardIlluminantD65FirstNm);
        const double last = static_cast<double>(Cie::kStandardIlluminantD65Count - 1);
        if (!(position >= 0.0) || position > last) return 0.0;
        const std::size_t index = static_cast<std::size_t>(position);
        const double fraction = position - static_cast<double>(index);
        const double low = Cie::kStandardIlluminantD65[index];
        if (fraction == 0.0) return low;
        return low + (Cie::kStandardIlluminantD65[index + 1] - low) * fraction;
    }

    std::size_t spectralSampleCount(const SpectralRange& range) noexcept {
        if (!(range.stepNm > 0.0) || !(range.lastNm >= range.firstNm) ||
            !std::isfinite(range.stepNm) || !std::isfinite(range.firstNm) ||
            !std::isfinite(range.lastNm)) {
            return 0;
        }
        // The small bias keeps the last sample when the step does not divide the
        // range exactly in binary (0.1 nm, for example).
        const double steps = std::floor((range.lastNm - range.firstNm) / range.stepNm + 1.0e-9);
        return static_cast<std::size_t>(steps) + 1;
    }

    Vec3 equalEnergyWhiteXyz(StandardObserver observer) noexcept {
        static const Vec3 whites[] = {
            scaledToUnitY(integrateSpectrumToXyz(EqualEnergySpectrum{},
                StandardObserver::Cie1931TwoDegree)),
            scaledToUnitY(integrateSpectrumToXyz(EqualEnergySpectrum{},
                StandardObserver::Cie2015TwoDegree)),
        };
        return whites[observer == StandardObserver::Cie2015TwoDegree ? 1 : 0];
    }

    Vec3 d65SpectrumWhiteXyz(StandardObserver observer) noexcept {
        static const Vec3 whites[] = {
            scaledToUnitY(integrateSpectrumToXyz(D65Spectrum{},
                StandardObserver::Cie1931TwoDegree)),
            scaledToUnitY(integrateSpectrumToXyz(D65Spectrum{},
                StandardObserver::Cie2015TwoDegree)),
        };
        return whites[observer == StandardObserver::Cie2015TwoDegree ? 1 : 0];
    }

    Mat3 observerToCie1931Matrix(StandardObserver observer) noexcept {
        static const Mat3 matrices[] = {
            buildObserverToCie1931(StandardObserver::Cie1931TwoDegree),
            buildObserverToCie1931(StandardObserver::Cie2015TwoDegree),
        };
        return matrices[observer == StandardObserver::Cie2015TwoDegree ? 1 : 0];
    }

    Mat3 xyzToAcesCgMatrix(const Vec3& sourceWhiteXyz) noexcept {
        return multiply(xyzToRgbMatrix(Primaries::Ap1),
            chromaticAdaptationMatrix(sourceWhiteXyz, xyToXyz(Whites::AcesD60),
                AdaptationMethod::Bradford));
    }

    double acesCgLuminance(const Vec3& acesCg) noexcept {
        static const Vec3 weights = rgbToXyzMatrix(Primaries::Ap1).rows[1];
        return weights[0] * acesCg[0] + weights[1] * acesCg[1] + weights[2] * acesCg[2];
    }

    Mat3 lightXyzToAcesCgMatrix(StandardObserver observer) noexcept {
        static const Mat3 matrices[] = {
            buildLightXyzToAcesCg(StandardObserver::Cie1931TwoDegree),
            buildLightXyzToAcesCg(StandardObserver::Cie2015TwoDegree),
        };
        return matrices[observer == StandardObserver::Cie2015TwoDegree ? 1 : 0];
    }

    Vec3 lightXyzToAcesCg(const Vec3& xyz, StandardObserver observer) noexcept {
        return multiply(lightXyzToAcesCgMatrix(observer), xyz);
    }

    Vec3 wavelengthToAcesCg(double wavelengthNm, StandardObserver observer) noexcept {
        return lightXyzToAcesCg(colorMatching(observer, wavelengthNm), observer);
    }

    std::string_view standardObserverName(StandardObserver observer) noexcept {
        return observer == StandardObserver::Cie2015TwoDegree ? "cie2015" : "cie1931";
    }

    std::optional<StandardObserver> parseStandardObserver(std::string_view name) noexcept {
        if (name == "cie1931") return StandardObserver::Cie1931TwoDegree;
        if (name == "cie2015") return StandardObserver::Cie2015TwoDegree;
        return std::nullopt;
    }

    Xy blackbodyChromaticity(double kelvin, StandardObserver observer) noexcept {
        const Vec3 xyz = integrateSpectrumToXyz(BlackbodySpectrum{ kelvin }, observer);
        const double sum = xyz[0] + xyz[1] + xyz[2];
        if (!(sum > 0.0) || !std::isfinite(sum)) return Whites::D65;
        return { xyz[0] / sum, xyz[1] / sum };
    }

    Vec3 blackbodyAcesCg(double kelvin, StandardObserver observer) noexcept {
        const Vec3 rgb = integrateSpectrumToAcesCg(BlackbodySpectrum{ kelvin }, observer);
        const double luminance = acesCgLuminance(rgb);
        if (!(luminance > 0.0) || !std::isfinite(luminance)) return { 1.0, 1.0, 1.0 };
        return { rgb[0] / luminance, rgb[1] / luminance, rgb[2] / luminance };
    }

    namespace {

        struct Uv { double u, v; };

        Uv toUv(const Xy& xy) noexcept {
            const double denominator = -2.0 * xy.x + 12.0 * xy.y + 3.0;
            return { 4.0 * xy.x / denominator, 6.0 * xy.y / denominator };
        }

        Xy toXy(const Uv& uv) noexcept {
            const double denominator = 2.0 * uv.u - 8.0 * uv.v + 4.0;
            return { 3.0 * uv.u / denominator, 2.0 * uv.v / denominator };
        }

    } // namespace

    Xy blackbodyChromaticity(double kelvin, double duv, StandardObserver observer) noexcept {
        const Xy locus = blackbodyChromaticity(kelvin, observer);
        if (duv == 0.0 || !std::isfinite(duv) || !(kelvin > 0.0) || !std::isfinite(kelvin))
            return locus;
        // The tangent points toward hotter colours; its clockwise normal points up in
        // v, above the locus, along the whole range.
        const Uv hotter = toUv(blackbodyChromaticity(kelvin * 1.005, observer));
        const Uv cooler = toUv(blackbodyChromaticity(kelvin / 1.005, observer));
        const double du = hotter.u - cooler.u;
        const double dv = hotter.v - cooler.v;
        const double length = std::sqrt(du * du + dv * dv);
        if (!(length > 0.0)) return locus;
        Uv uv = toUv(locus);
        uv.u += duv * dv / length;
        uv.v -= duv * du / length;
        return toXy(uv);
    }

    Vec3 blackbodyAcesCg(double kelvin, double duv, StandardObserver observer) noexcept {
        if (duv == 0.0 || !std::isfinite(duv)) return blackbodyAcesCg(kelvin, observer);
        const Xy xy = blackbodyChromaticity(kelvin, duv, observer);
        if (!(xy.y > 0.0)) return blackbodyAcesCg(kelvin, observer);
        Vec3 rgb = lightXyzToAcesCg({ xy.x / xy.y, 1.0, (1.0 - xy.x - xy.y) / xy.y },
            observer);
        for (double& component : rgb) component = std::max(component, 0.0);
        const double luminance = acesCgLuminance(rgb);
        if (!(luminance > 0.0) || !std::isfinite(luminance)) return { 1.0, 1.0, 1.0 };
        return { rgb[0] / luminance, rgb[1] / luminance, rgb[2] / luminance };
    }

    double blackbodyLuminanceNits(double kelvin) noexcept {
        const Vec3 xyz = integrateSpectrumToXyz(BlackbodySpectrum{ kelvin },
            StandardObserver::Cie1931TwoDegree);
        return Physics::MaximumLuminousEfficacy * xyz[1];
    }

    Vec3 surfaceXyzToAcesCg(const Vec3& xyz, const Vec3& illuminantWhiteXyz) noexcept {
        return multiply(xyzToAcesCgMatrix(illuminantWhiteXyz), xyz);
    }

} // namespace Iridium::Color
