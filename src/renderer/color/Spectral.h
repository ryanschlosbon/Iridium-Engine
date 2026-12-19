#pragma once

// Spectral foundation (M9d D1, ADR-0018 decision 7 and Amendment 2).
//
// The one place where a physical spectrum becomes an engine colour. The renderer
// stays RGB (ACEScg); the few inputs that depend continuously on wavelength
// (blackbody emitters, thin-film interference, dispersion) are integrated here and
// projected to ACEScg once.
//
// Pure, deterministic, double precision, no allocation. Nothing here runs per pixel:
// callers evaluate it when a value changes, or in tests and bakes. The CIE tables
// sit under renderer/color/cie/ with their own licence (CC BY-SA 4.0).
//
// Conventions:
//   - Wavelengths are in nanometres, in air, as tabulated by the CIE.
//   - A spectrum is any callable `double(double wavelengthNm)`.
//   - Integrals are the CIE summation: samples at `firstNm + i * stepNm`, each
//     weighted by `stepNm`. At the default 1 nm step every sample is a table row.
//   - XYZ belongs to the observer that produced it. CIE 1931 is the default, and is
//     the observer every RGB colour space (ACEScg, sRGB, Rec.2020) is defined by.

#include "renderer/color/ColorScience.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace Iridium::Color {

    // ------------------------------------------------------------ observers

    enum class StandardObserver : uint8_t {
        // CIE 1931 2 degree colour-matching functions, 360 nm to 830 nm.
        Cie1931TwoDegree,
        // CIE 2015 cone-fundamental-based 2 degree functions (CIE 170-2:2015),
        // 390 nm to 830 nm. A better model of the eye, but no RGB colour space is
        // defined by it: see observerToCie1931Matrix.
        Cie2015TwoDegree,
    };

    inline constexpr StandardObserver DefaultObserver = StandardObserver::Cie1931TwoDegree;
    // What a project uses unless it says otherwise (owner, M9d gate 3, 2026-12-19).
    // DefaultObserver above stays CIE 1931: it is the observer colour spaces are
    // defined by and the default of the functions here; the measurement route pins it.
    inline constexpr StandardObserver ProductDefaultObserver =
        StandardObserver::Cie2015TwoDegree;

    // "cie1931" and "cie2015": the names the command line and project file use.
    [[nodiscard]] std::string_view standardObserverName(StandardObserver observer) noexcept;
    [[nodiscard]] std::optional<StandardObserver> parseStandardObserver(
        std::string_view name) noexcept;

    struct ObserverTable {
        // Wavelength of the first row; rows are 1 nm apart.
        int firstNm = 0;
        // (x-bar, y-bar, z-bar) per row.
        std::span<const double[3]> samples;

        [[nodiscard]] int lastNm() const noexcept {
            return firstNm + static_cast<int>(samples.size()) - 1;
        }
    };

    [[nodiscard]] const ObserverTable& observerTable(StandardObserver observer) noexcept;

    // (x-bar, y-bar, z-bar) at a wavelength: the table row at whole nanometres, linear
    // interpolation between rows, zero outside the table.
    [[nodiscard]] Vec3 colorMatching(StandardObserver observer,
        double wavelengthNm) noexcept;

    // ------------------------------------------------------------ Planck

    namespace Physics {
        // Exact SI values (2019 redefinition).
        inline constexpr double PlanckConstant = 6.62607015e-34;    // J s
        inline constexpr double SpeedOfLight = 299792458.0;         // m / s
        inline constexpr double BoltzmannConstant = 1.380649e-23;   // J / K
        // c1L = 2 h c^2, the first radiation constant for spectral radiance (W m^2 / sr).
        inline constexpr double FirstRadiationConstantForRadiance =
            2.0 * PlanckConstant * SpeedOfLight * SpeedOfLight;
        // c2 = h c / k = 1.438776877...e-2 m K.
        inline constexpr double SecondRadiationConstant =
            PlanckConstant * SpeedOfLight / BoltzmannConstant;
        // Km, lumens per watt at the peak of the photopic curve V(lambda). The SI
        // fixes 683 lm/W at 540 THz, which is 555.016 nm, just off the peak.
        inline constexpr double MaximumLuminousEfficacy = 683.002;
    } // namespace Physics

    // Blackbody spectral radiance in W / (sr m^2 nm). Zero for a wavelength or
    // temperature that is not positive and finite.
    [[nodiscard]] double planckSpectralRadiance(double wavelengthNm,
        double kelvin) noexcept;

    // CIE standard illuminant D65 (average daylight), relative spectral power with 100
    // at 560 nm: the table row at whole nanometres, linear interpolation between rows
    // (as the CIE specifies), zero outside 300 nm to 830 nm.
    [[nodiscard]] double standardIlluminantD65(double wavelengthNm) noexcept;

    // Ready-made spectra.
    struct D65Spectrum {
        [[nodiscard]] double operator()(double wavelengthNm) const noexcept {
            return standardIlluminantD65(wavelengthNm);
        }
    };
    struct EqualEnergySpectrum {
        [[nodiscard]] double operator()(double) const noexcept { return 1.0; }
    };
    struct BlackbodySpectrum {
        double kelvin = 6500.0;
        [[nodiscard]] double operator()(double wavelengthNm) const noexcept {
            return planckSpectralRadiance(wavelengthNm, kelvin);
        }
    };

    // ------------------------------------------------------------ integration

    struct SpectralRange {
        double firstNm = 360.0;
        double lastNm = 830.0;
        double stepNm = 1.0;
    };

    // Number of samples in a range (0 for an empty or invalid one).
    [[nodiscard]] std::size_t spectralSampleCount(const SpectralRange& range) noexcept;

    // XYZ of a spectrum under an observer: sum of spectrum * colour matching * step.
    // The result has the spectrum's units times nanometres; Y is not normalised.
    template <typename Spectrum>
    [[nodiscard]] Vec3 integrateSpectrumToXyz(Spectrum&& spectrum,
        StandardObserver observer = DefaultObserver, SpectralRange range = {}) {
        Vec3 sum{};
        const std::size_t count = spectralSampleCount(range);
        for (std::size_t i = 0; i < count; ++i) {
            const double wavelength = range.firstNm + static_cast<double>(i) * range.stepNm;
            const double power = spectrum(wavelength);
            const Vec3 matching = colorMatching(observer, wavelength);
            sum[0] += power * matching[0];
            sum[1] += power * matching[1];
            sum[2] += power * matching[2];
        }
        return { sum[0] * range.stepNm, sum[1] * range.stepNm, sum[2] * range.stepNm };
    }

    // ------------------------------------------------------------ projection

    // XYZ of the equal-energy spectrum under an observer, scaled to Y = 1.
    [[nodiscard]] Vec3 equalEnergyWhiteXyz(StandardObserver observer) noexcept;

    // XYZ of the D65 spectrum under an observer, scaled to Y = 1. For CIE 1931 this
    // is (0.31272, 0.32903) in xy: the spectrum itself, a little more exact than the
    // four-decimal Whites::D65 that the colour spaces quote.
    [[nodiscard]] Vec3 d65SpectrumWhiteXyz(StandardObserver observer) noexcept;

    // XYZ under `observer` to CIE 1931 XYZ. The identity for CIE 1931.
    //
    // For another observer this is an alignment, not an exact conversion (none
    // exists): a Bradford scaling that puts the D65 spectrum as that observer sees it
    // on the D65 spectrum as CIE 1931 sees it. After it, the CIE 1931 matrices of the
    // colour spaces apply. Daylight is therefore the same colour under every
    // observer, and the observers differ only on other spectra.
    [[nodiscard]] Mat3 observerToCie1931Matrix(StandardObserver observer) noexcept;

    // XYZ to ACEScg, adapting `sourceWhiteXyz` to the ACES white with Bradford, so the
    // source white becomes RGB (1, 1, 1) times its luminance.
    [[nodiscard]] Mat3 xyzToAcesCgMatrix(const Vec3& sourceWhiteXyz) noexcept;

    // Luminance of an ACEScg colour (the Y row of the AP1 primary matrix).
    [[nodiscard]] double acesCgLuminance(const Vec3& acesCg) noexcept;

    // Light convention: XYZ of emitted light under `observer` to ACEScg, adapting D65
    // to the ACES white. This is the adaptation of the engine's Rec.709 matrix, so
    // light with D65's chromaticity is RGB white, and a light authored in Rec.709 and
    // the same light given as a spectrum agree.
    [[nodiscard]] Mat3 lightXyzToAcesCgMatrix(StandardObserver observer) noexcept;
    [[nodiscard]] Vec3 lightXyzToAcesCg(const Vec3& xyz,
        StandardObserver observer = DefaultObserver) noexcept;

    // Light of a spectrum in ACEScg, in the spectrum's units times nanometres.
    template <typename Spectrum>
    [[nodiscard]] Vec3 integrateSpectrumToAcesCg(Spectrum&& spectrum,
        StandardObserver observer = DefaultObserver, SpectralRange range = {}) {
        return lightXyzToAcesCg(
            integrateSpectrumToXyz(static_cast<Spectrum&&>(spectrum), observer, range),
            observer);
    }

    // ACEScg of light of a single wavelength with unit radiant power per nanometre.
    // Components can be negative: most of the spectral locus lies outside AP1.
    [[nodiscard]] Vec3 wavelengthToAcesCg(double wavelengthNm,
        StandardObserver observer = DefaultObserver) noexcept;

    // ------------------------------------------------------------ blackbody

    // Chromaticity of a blackbody under an observer (CIE 1931 xy for the default
    // observer). Returns D65 for a temperature that is not positive and finite.
    [[nodiscard]] Xy blackbodyChromaticity(double kelvin,
        StandardObserver observer = DefaultObserver) noexcept;

    // Colour of a blackbody in ACEScg, scaled to luminance 1 so it can tint a light
    // without changing its photometric intensity. Returns white for a temperature
    // that is not positive and finite. Components are not clamped. They are positive
    // from 1,000 K to 40,000 K under both observers (tested).
    [[nodiscard]] Vec3 blackbodyAcesCg(double kelvin,
        StandardObserver observer = DefaultObserver) noexcept;

    // A blackbody colour moved off the Planckian locus by `duv`, the distance in the
    // CIE 1960 (u, v) diagram at right angles to the locus: positive is above it
    // (greener), negative below (more magenta). Real lamps sit a little off the
    // locus; +-0.006 is the ANSI tolerance for white LEDs. `duv` of 0 is exactly the
    // blackbody. Under CIE 2015 the same construction is applied to that observer's
    // own chromaticity, which is what keeps a tint of 0 on its locus.
    [[nodiscard]] Xy blackbodyChromaticity(double kelvin, double duv,
        StandardObserver observer = DefaultObserver) noexcept;

    // The same colour in ACEScg at luminance 1. A component that falls outside AP1
    // (a strong tint at a very low temperature) is clamped to zero and the result
    // rescaled to luminance 1.
    [[nodiscard]] Vec3 blackbodyAcesCg(double kelvin, double duv,
        StandardObserver observer = DefaultObserver) noexcept;

    // Luminance of a blackbody surface in cd/m^2 (nits). Photometric units are
    // defined by V(lambda), the y-bar of CIE 1931, whichever observer gives colour.
    [[nodiscard]] double blackbodyLuminanceNits(double kelvin) noexcept;

    // ------------------------------------------------------------ surface factors

    // Reflected or transmitted XYZ (relative to an illuminant white of the same
    // observer, both with white Y = 1) to ACEScg. The illuminant white becomes RGB
    // white, so a factor of 1 at every wavelength is RGB (1, 1, 1).
    [[nodiscard]] Vec3 surfaceXyzToAcesCg(const Vec3& xyz,
        const Vec3& illuminantWhiteXyz) noexcept;

    // CPU reference integrator for a reflectance or transmittance spectrum: the RGB
    // factor a surface with that spectrum has under `illuminant`. This is the
    // reference the thin-film and dispersion approximations are measured against.
    template <typename Factor, typename Illuminant>
    [[nodiscard]] Vec3 integrateFactorToAcesCg(Factor&& factor, Illuminant&& illuminant,
        StandardObserver observer = DefaultObserver, SpectralRange range = {}) {
        Vec3 white{};
        Vec3 surface{};
        const std::size_t count = spectralSampleCount(range);
        for (std::size_t i = 0; i < count; ++i) {
            const double wavelength = range.firstNm + static_cast<double>(i) * range.stepNm;
            const double power = illuminant(wavelength);
            const double value = factor(wavelength);
            const Vec3 matching = colorMatching(observer, wavelength);
            for (std::size_t c = 0; c < 3; ++c) {
                white[c] += power * matching[c];
                surface[c] += power * value * matching[c];
            }
        }
        if (!(white[1] > 0.0)) return {};
        const double scale = 1.0 / white[1];
        return surfaceXyzToAcesCg(
            { surface[0] * scale, surface[1] * scale, surface[2] * scale },
            { white[0] * scale, 1.0, white[2] * scale });
    }

} // namespace Iridium::Color
