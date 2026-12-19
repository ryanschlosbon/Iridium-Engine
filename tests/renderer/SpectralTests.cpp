// M9d D1: the spectral foundation (renderer/color/Spectral.h).
//
// References:
//   - CIE standard illuminant A is a Planckian radiator at 2,848 K with the 1931 value
//     of the second radiation constant, c2 = 1.4350e-2 m K. With today's c2 that is
//     2,848 * c2 / 1.4350e-2 K. CIE 15 gives its CIE 1931 chromaticity as
//     x = 0.44758, y = 0.40745.
//   - Planckian chromaticities to four decimals for c2 = 1.4388e-2 m K, as tabulated in
//     colorimetry references. The D1 decision log records that a separate Python
//     integration of the CIE table reproduces them.
//   - Krystek (1985), the rational fit of the Planckian locus already used by the
//     colour grade (planckianXy): an independent published approximation.
//   - The candela was defined until 1979 as 1/600,000 of a square metre of a blackbody
//     at the freezing point of platinum (2,042 K on the scale of the time), and the
//     683 lm/W of the present definition was chosen for continuity with it.
//   - Wien's displacement law: the radiance peak is at 2,897.77 um K / T.
//   - CIE standard illuminant D65: 100 at 560 nm; its CIE 1931 chromaticity is
//     x = 0.31272, y = 0.32903 (CIE 15). The CIE metadata gives 93.2372 at 419 nm and
//     a column sum of 40852.204 as validation values.
//   - Column sums of the two CIE observer tables, computed from the published CSV
//     files.

#include "renderer/color/ColorGrade.h"
#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"
#include "renderer/color/Spectral.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>

namespace {

    using namespace Iridium::Color;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    constexpr StandardObserver Observers[] = { StandardObserver::Cie1931TwoDegree,
        StandardObserver::Cie2015TwoDegree };

    [[nodiscard]] bool near(double actual, double expected, double tolerance) {
        if (std::abs(actual - expected) <= tolerance) return true;
        std::cerr << "  " << actual << " expected " << expected << " (tolerance "
            << tolerance << ")\n";
        return false;
    }

    [[nodiscard]] bool nearVec(const Vec3& actual, const Vec3& expected,
        double tolerance) {
        for (size_t i = 0; i < 3; ++i) {
            if (!near(actual[i], expected[i], tolerance)) {
                std::cerr << "  component " << i << '\n';
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] Vec3 columnSums(const ObserverTable& table) {
        Vec3 sums{};
        for (const auto& row : table.samples) {
            for (size_t c = 0; c < 3; ++c) sums[c] += row[c];
        }
        return sums;
    }

    bool testTables() {
        const ObserverTable& cie1931 = observerTable(StandardObserver::Cie1931TwoDegree);
        CHECK(cie1931.firstNm == 360 && cie1931.lastNm() == 830);
        CHECK(cie1931.samples.size() == 471);
        CHECK(cie1931.samples[0][0] == 0.000129900000);
        CHECK(cie1931.samples[470][1] == 0.0000004518100);
        // V(lambda) peaks at exactly 1 at 555 nm.
        CHECK(cie1931.samples[555 - 360][1] == 1.0);
        CHECK(nearVec(columnSums(cie1931),
            { 106.8654694896, 106.8569171012, 106.8922512786 }, 1.0e-9));

        const ObserverTable& cie2015 = observerTable(StandardObserver::Cie2015TwoDegree);
        CHECK(cie2015.firstNm == 390 && cie2015.lastNm() == 830);
        CHECK(cie2015.samples.size() == 441);
        CHECK(cie2015.samples[0][0] == 3.769647e-03);
        CHECK(cie2015.samples[440][1] == 7.053860e-07);
        CHECK(cie2015.samples[440][2] == 0.0);
        CHECK(nearVec(columnSums(cie2015),
            { 113.0423183301, 113.0423145713, 113.0423147917 }, 1.0e-9));

        for (const StandardObserver observer : Observers) {
            for (const auto& row : observerTable(observer).samples) {
                CHECK(row[0] >= 0.0 && row[1] >= 0.0 && row[2] >= 0.0);
            }
        }
        return true;
    }

    bool testD65Spectrum() {
        CHECK(standardIlluminantD65(560.0) == 100.0);
        CHECK(standardIlluminantD65(419.0) == 93.2372);
        CHECK(standardIlluminantD65(300.0) == 0.0341);
        CHECK(standardIlluminantD65(830.0) == 60.3125);
        CHECK(standardIlluminantD65(299.9) == 0.0);
        CHECK(standardIlluminantD65(830.1) == 0.0);
        CHECK(standardIlluminantD65(std::numeric_limits<double>::quiet_NaN()) == 0.0);
        CHECK(near(standardIlluminantD65(300.5), 0.5 * (0.0341 + 0.36014), 1.0e-15));
        double sum = 0.0;
        for (int nm = 300; nm <= 830; ++nm) sum += standardIlluminantD65(nm);
        CHECK(near(sum, 40852.204, 1.0e-6));

        // The spectrum's chromaticity under CIE 1931, and how close the four-decimal
        // D65 of the colour spaces is to it.
        const Vec3 white = d65SpectrumWhiteXyz(StandardObserver::Cie1931TwoDegree);
        const double total = white[0] + white[1] + white[2];
        CHECK(white[1] == 1.0);
        CHECK(near(white[0] / total, 0.31272, 1.0e-5));
        CHECK(near(white[1] / total, 0.32903, 1.0e-5));
        CHECK(near(white[0] / total, Whites::D65.x, 5.0e-5));
        CHECK(near(white[1] / total, Whites::D65.y, 5.0e-5));
        return true;
    }

    bool testColorMatching() {
        const StandardObserver cie1931 = StandardObserver::Cie1931TwoDegree;
        const ObserverTable& table = observerTable(cie1931);
        // Whole nanometres return the row itself, bit for bit.
        const Vec3 at500 = colorMatching(cie1931, 500.0);
        CHECK(at500[0] == table.samples[140][0] && at500[1] == table.samples[140][1] &&
            at500[2] == table.samples[140][2]);
        const Vec3 at830 = colorMatching(cie1931, 830.0);
        CHECK(at830[1] == table.samples[470][1]);
        // Linear interpolation between rows.
        const Vec3 half = colorMatching(cie1931, 500.5);
        for (size_t c = 0; c < 3; ++c) {
            CHECK(near(half[c], 0.5 * (table.samples[140][c] + table.samples[141][c]),
                1.0e-15));
        }
        // Zero outside the table, and for NaN.
        const Vec3 zero{};
        CHECK(colorMatching(cie1931, 359.999) == zero);
        CHECK(colorMatching(cie1931, 830.001) == zero);
        CHECK(colorMatching(cie1931, std::numeric_limits<double>::quiet_NaN()) == zero);
        CHECK(colorMatching(StandardObserver::Cie2015TwoDegree, 389.5) == zero);
        CHECK(colorMatching(StandardObserver::Cie2015TwoDegree, 390.0)[0] == 3.769647e-03);
        return true;
    }

    bool testSampleCount() {
        CHECK(spectralSampleCount({}) == 471);
        CHECK(spectralSampleCount({ 360.0, 830.0, 5.0 }) == 95);
        CHECK(spectralSampleCount({ 360.0, 830.0, 0.1 }) == 4701);
        CHECK(spectralSampleCount({ 400.0, 400.0, 1.0 }) == 1);
        CHECK(spectralSampleCount({ 400.0, 399.0, 1.0 }) == 0);
        CHECK(spectralSampleCount({ 360.0, 830.0, 0.0 }) == 0);
        CHECK(spectralSampleCount({ 360.0, 830.0, -1.0 }) == 0);
        return true;
    }

    bool testPlanck() {
        CHECK(near(Physics::SecondRadiationConstant, 1.438776877e-2, 1.0e-11));
        CHECK(near(Physics::FirstRadiationConstantForRadiance, 1.191042972e-16, 1.0e-25));
        CHECK(planckSpectralRadiance(0.0, 5000.0) == 0.0);
        CHECK(planckSpectralRadiance(500.0, 0.0) == 0.0);
        CHECK(planckSpectralRadiance(500.0, -1.0) == 0.0);
        CHECK(planckSpectralRadiance(500.0, std::numeric_limits<double>::infinity()) == 0.0);
        // The cold, short end underflows to zero instead of NaN.
        CHECK(planckSpectralRadiance(360.0, 10.0) == 0.0);

        // Wien's displacement law.
        for (const double kelvin : { 4000.0, 5000.0, 6500.0 }) {
            double peakNm = 0.0;
            double peak = 0.0;
            for (double nm = 300.0; nm <= 900.0; nm += 0.25) {
                const double radiance = planckSpectralRadiance(nm, kelvin);
                if (radiance > peak) { peak = radiance; peakNm = nm; }
            }
            CHECK(near(peakNm, 2.897771955e6 / kelvin, 0.25));
        }
        // Radiance rises with temperature at every wavelength.
        for (const double nm : { 380.0, 555.0, 780.0 }) {
            CHECK(planckSpectralRadiance(nm, 3000.0) < planckSpectralRadiance(nm, 3001.0));
        }
        return true;
    }

    bool testEqualEnergyWhite() {
        const Vec3 white1931 = equalEnergyWhiteXyz(StandardObserver::Cie1931TwoDegree);
        const double sum1931 = white1931[0] + white1931[1] + white1931[2];
        CHECK(white1931[1] == 1.0);
        // The 1 nm table gives (0.33331, 0.33329), not exactly 1/3.
        CHECK(near(white1931[0] / sum1931, 1.0 / 3.0, 1.0e-4));
        CHECK(near(white1931[1] / sum1931, 1.0 / 3.0, 1.0e-4));
        // CIE 170-2 normalises its functions to equal areas.
        const Vec3 white2015 = equalEnergyWhiteXyz(StandardObserver::Cie2015TwoDegree);
        const double sum2015 = white2015[0] + white2015[1] + white2015[2];
        CHECK(near(white2015[0] / sum2015, 1.0 / 3.0, 1.0e-7));
        CHECK(near(white2015[1] / sum2015, 1.0 / 3.0, 1.0e-7));
        return true;
    }

    bool testIlluminantA() {
        const double kelvin = 2848.0 * Physics::SecondRadiationConstant / 1.4350e-2;
        const Xy xy = blackbodyChromaticity(kelvin);
        CHECK(near(xy.x, 0.44758, 2.0e-5));
        CHECK(near(xy.y, 0.40745, 2.0e-5));
        return true;
    }

    bool testPlanckianLocus() {
        struct Row { double kelvin; double x; double y; };
        // Four-decimal tabulation for c2 = 1.4388e-2 m K.
        constexpr Row published[] = {
            { 1000.0, 0.6528, 0.3444 }, { 2000.0, 0.5267, 0.4133 },
            { 3000.0, 0.4369, 0.4041 }, { 4000.0, 0.3804, 0.3767 },
            { 5000.0, 0.3451, 0.3516 }, { 6000.0, 0.3221, 0.3318 },
            { 7000.0, 0.3064, 0.3166 }, { 8000.0, 0.2952, 0.3048 },
            { 10000.0, 0.2807, 0.2884 },
        };
        const double c2Scale = Physics::SecondRadiationConstant / 1.4388e-2;
        for (const Row& row : published) {
            const Xy xy = blackbodyChromaticity(row.kelvin * c2Scale);
            CHECK(near(xy.x, row.x, 1.5e-4));
            CHECK(near(xy.y, row.y, 1.5e-4));
        }
        // Krystek's fit, over the range it was fitted for.
        for (double kelvin = 1000.0; kelvin <= 15000.0; kelvin += 250.0) {
            const Xy xy = blackbodyChromaticity(kelvin);
            const glm::dvec2 fit = planckianXy(kelvin, 0.0);
            CHECK(near(xy.x, fit.x, 5.0e-4));
            CHECK(near(xy.y, fit.y, 5.0e-4));
        }
        // Not positive or not finite: D65.
        CHECK(blackbodyChromaticity(0.0).x == Whites::D65.x);
        CHECK(blackbodyChromaticity(std::numeric_limits<double>::quiet_NaN()).y ==
            Whites::D65.y);
        return true;
    }

    bool testStepConvergence() {
        for (const StandardObserver observer : Observers) {
            for (const double kelvin : { 2000.0, 6500.0, 20000.0 }) {
                const auto chromaticity = [&](double step) {
                    const Vec3 xyz = integrateSpectrumToXyz(BlackbodySpectrum{ kelvin },
                        observer, { 360.0, 830.0, step });
                    const double sum = xyz[0] + xyz[1] + xyz[2];
                    return Xy{ xyz[0] / sum, xyz[1] / sum };
                };
                const Xy fine = chromaticity(0.1);
                const Xy native = chromaticity(1.0);
                const Xy coarse = chromaticity(5.0);
                // Measured, 1 nm against 0.1 nm: up to 2e-6 for CIE 1931 and 1.7e-5
                // for CIE 2015, whose table starts abruptly at 390 nm, so the weight
                // of its first row depends on the step. Both are far below a visible
                // difference (about 1e-3).
                CHECK(near(native.x, fine.x, 2.5e-5) && near(native.y, fine.y, 2.5e-5));
                CHECK(near(coarse.x, fine.x, 2.0e-4) && near(coarse.y, fine.y, 2.0e-4));
            }
        }
        // The absolute integral converges too (luminance, not just chromaticity).
        const double native = integrateSpectrumToXyz(BlackbodySpectrum{ 6500.0 })[1];
        const double fine = integrateSpectrumToXyz(BlackbodySpectrum{ 6500.0 },
            DefaultObserver, { 360.0, 830.0, 0.1 })[1];
        CHECK(near(native / fine, 1.0, 1.0e-6));
        return true;
    }

    bool testLightProjection() {
        const StandardObserver cie1931 = StandardObserver::Cie1931TwoDegree;
        // D65 light is RGB white.
        CHECK(nearVec(lightXyzToAcesCg(xyToXyz(Whites::D65)), { 1.0, 1.0, 1.0 }, 1.0e-12));
        CHECK(near(acesCgLuminance({ 1.0, 1.0, 1.0 }), 1.0, 1.0e-12));
        // The same adaptation as the frozen Rec.709 -> ACEScg matrix: a Rec.709 primary
        // given as XYZ lands where the engine's matrix puts it.
        const Mat3 rec709ToXyz = rgbToXyzMatrix(Primaries::Rec709);
        const Rgb primaries[] = { { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 }, { 0.0, 0.0, 1.0 } };
        for (const Rgb& primary : primaries) {
            const Vec3 viaXyz = lightXyzToAcesCg(multiply(rec709ToXyz, toVec3(primary)));
            CHECK(nearVec(viaXyz, toVec3(linearSrgbToAcesCg(primary)), 1.0e-6));
        }
        // CIE 1931 needs no alignment.
        const Mat3 identity = identityMatrix();
        const Mat3 alignment1931 = observerToCie1931Matrix(cie1931);
        for (size_t row = 0; row < 3; ++row) {
            CHECK(alignment1931.rows[row] == identity.rows[row]);
        }
        // CIE 2015: the D65 spectrum lands where CIE 1931 sees it, and the alignment
        // stays a small correction.
        const StandardObserver cie2015 = StandardObserver::Cie2015TwoDegree;
        const Mat3 alignment2015 = observerToCie1931Matrix(cie2015);
        CHECK(nearVec(multiply(alignment2015, d65SpectrumWhiteXyz(cie2015)),
            d65SpectrumWhiteXyz(cie1931), 1.0e-12));
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column) {
                CHECK(near(alignment2015.rows[row][column], row == column ? 1.0 : 0.0,
                    0.02));
            }
        }
        // Daylight is the same colour under both observers, and is RGB white to the
        // rounding of the four-decimal D65 (about 2e-4).
        const auto unitLuminance = [](const Vec3& rgb) {
            const double luminance = acesCgLuminance(rgb);
            return Vec3{ rgb[0] / luminance, rgb[1] / luminance, rgb[2] / luminance };
        };
        const Vec3 daylight1931 = unitLuminance(integrateSpectrumToAcesCg(D65Spectrum{},
            cie1931));
        const Vec3 daylight2015 = unitLuminance(integrateSpectrumToAcesCg(D65Spectrum{},
            cie2015));
        CHECK(nearVec(daylight2015, daylight1931, 1.0e-12));
        CHECK(nearVec(daylight1931, { 1.0, 1.0, 1.0 }, 3.0e-4));
        // Spectrum to ACEScg is the XYZ integral followed by the light matrix.
        for (const StandardObserver observer : Observers) {
            const BlackbodySpectrum spectrum{ 4000.0 };
            CHECK(nearVec(integrateSpectrumToAcesCg(spectrum, observer),
                lightXyzToAcesCg(integrateSpectrumToXyz(spectrum, observer), observer),
                0.0));
        }
        return true;
    }

    bool testBlackbodyColor() {
        for (const StandardObserver observer : Observers) {
            double previousRatio = std::numeric_limits<double>::infinity();
            for (double kelvin = 1000.0; kelvin <= 40000.0; kelvin *= 1.05) {
                const Vec3 rgb = blackbodyAcesCg(kelvin, observer);
                CHECK(near(acesCgLuminance(rgb), 1.0, 1.0e-12));
                // Inside AP1 over the range lights will offer.
                CHECK(rgb[0] > 0.0 && rgb[1] > 0.0 && rgb[2] > 0.0);
                // Red over blue falls steadily as the body gets hotter.
                const double ratio = rgb[0] / rgb[2];
                CHECK(ratio < previousRatio);
                previousRatio = ratio;
            }
            const Vec3 warm = blackbodyAcesCg(2700.0, observer);
            CHECK(warm[0] > warm[1] && warm[1] > warm[2]);
            const Vec3 cool = blackbodyAcesCg(15000.0, observer);
            CHECK(cool[2] > cool[1] && cool[1] > cool[0]);
            // Near daylight the colour is close to white, but not white: D65 is not
            // on the Planckian locus.
            const Vec3 daylight = blackbodyAcesCg(6504.0, observer);
            CHECK(nearVec(daylight, { 1.0, 1.0, 1.0 }, 0.05));
        }
        const Vec3 white{ 1.0, 1.0, 1.0 };
        CHECK(blackbodyAcesCg(0.0) == white);
        CHECK(blackbodyAcesCg(std::numeric_limits<double>::quiet_NaN()) == white);

        // The two observers agree closely but not exactly on a broadband spectrum:
        // within 0.07 per channel from 1,000 K to 40,000 K, about 0.02 at 3,000 K.
        for (double kelvin = 1000.0; kelvin <= 40000.0; kelvin *= 1.25) {
            CHECK(nearVec(blackbodyAcesCg(kelvin, StandardObserver::Cie1931TwoDegree),
                blackbodyAcesCg(kelvin, StandardObserver::Cie2015TwoDegree), 0.07));
        }
        const Vec3 a = blackbodyAcesCg(3000.0, StandardObserver::Cie1931TwoDegree);
        const Vec3 b = blackbodyAcesCg(3000.0, StandardObserver::Cie2015TwoDegree);
        CHECK(near(b[0] - a[0], 0.0203, 5.0e-4));
        CHECK(near(b[2] - a[2], -0.0114, 5.0e-4));
        return true;
    }

    // M9d D4: a tint off the Planckian locus (Duv).
    bool testBlackbodyTint() {
        const auto uv = [](const Xy& xy) {
            const double d = -2.0 * xy.x + 12.0 * xy.y + 3.0;
            return std::array<double, 2>{ 4.0 * xy.x / d, 6.0 * xy.y / d };
        };
        for (const StandardObserver observer : Observers) {
            for (double kelvin = 1000.0; kelvin <= 40000.0; kelvin *= 1.3) {
                // No tint is exactly the blackbody.
                const Xy locus = blackbodyChromaticity(kelvin, observer);
                const Xy same = blackbodyChromaticity(kelvin, 0.0, observer);
                CHECK(same.x == locus.x && same.y == locus.y);
                CHECK(blackbodyAcesCg(kelvin, 0.0, observer) ==
                    blackbodyAcesCg(kelvin, observer));
                const auto base = uv(locus);
                const auto hotter = uv(blackbodyChromaticity(kelvin * 1.01, observer));
                for (const double duv : { -0.02, -0.006, 0.006, 0.02 }) {
                    const auto moved = uv(blackbodyChromaticity(kelvin, duv, observer));
                    const double du = moved[0] - base[0], dv = moved[1] - base[1];
                    // The offset has length |duv|, positive raises v, and it is at
                    // right angles to the locus.
                    CHECK(near(std::hypot(du, dv), std::abs(duv), 1.0e-9));
                    CHECK((dv > 0.0) == (duv > 0.0));
                    const double tu = hotter[0] - base[0], tv = hotter[1] - base[1];
                    CHECK(std::abs(du * tu + dv * tv) <
                        0.02 * std::abs(duv) * std::hypot(tu, tv));
                    // In ACEScg: luminance 1, nothing negative, and a positive tint
                    // is greener than the blackbody.
                    const Vec3 rgb = blackbodyAcesCg(kelvin, duv, observer);
                    CHECK(near(acesCgLuminance(rgb), 1.0, 1.0e-12));
                    CHECK(rgb[0] >= 0.0 && rgb[1] >= 0.0 && rgb[2] >= 0.0);
                    const Vec3 plain = blackbodyAcesCg(kelvin, observer);
                    CHECK((rgb[1] > plain[1]) == (duv > 0.0));
                }
            }
        }
        // CIE D65 sits at a correlated colour temperature of 6,504 K, about 0.0032
        // above the locus: the blackbody with that tint is D65, and an RGB-white light.
        const Xy d65 = blackbodyChromaticity(6504.0, 0.0032);
        CHECK(near(d65.x, 0.31272, 2.0e-4) && near(d65.y, 0.32903, 2.0e-4));
        CHECK(nearVec(blackbodyAcesCg(6504.0, 0.0032), { 1.0, 1.0, 1.0 }, 2.0e-3));
        // The colour grade's white balance uses Krystek's fit of the same locus with
        // the same tint construction: an independent check of sign and size. A wrong
        // sign would differ by about 0.03. The fit is good to about 0.0007 on the
        // locus, and its tangent is a degree or two off, which adds up to 0.0008 at a
        // tint of 0.02.
        for (const double kelvin : { 2000.0, 3200.0, 5600.0, 9000.0, 15000.0 }) {
            for (const double duv : { -0.02, 0.0, 0.02 }) {
                const Xy exact = blackbodyChromaticity(kelvin, duv);
                const glm::dvec2 fit = planckianXy(kelvin, duv);
                const double tolerance = 7.0e-4 + 0.04 * std::abs(duv);
                CHECK(near(exact.x, fit.x, tolerance) && near(exact.y, fit.y, tolerance));
            }
        }
        // Not finite: the blackbody.
        CHECK(blackbodyAcesCg(3000.0, std::numeric_limits<double>::quiet_NaN()) ==
            blackbodyAcesCg(3000.0));
        return true;
    }

    bool testBlackbodyLuminance() {
        // The old candela: 600,000 cd/m^2 at the freezing point of platinum.
        CHECK(near(blackbodyLuminanceNits(2042.0) / 6.0e5, 1.0, 0.01));
        CHECK(blackbodyLuminanceNits(0.0) == 0.0);
        CHECK(blackbodyLuminanceNits(3000.0) > blackbodyLuminanceNits(2999.0));
        // Luminance is defined by V(lambda): Km times the Y integral of CIE 1931.
        const double y = integrateSpectrumToXyz(BlackbodySpectrum{ 5000.0 },
            StandardObserver::Cie1931TwoDegree)[1];
        CHECK(blackbodyLuminanceNits(5000.0) == Physics::MaximumLuminousEfficacy * y);
        return true;
    }

    bool testWavelengthColor() {
        // Unit luminance weight at the peak of V(lambda), and the three ends of the
        // spectrum have the expected dominant channel.
        const Vec3 green = wavelengthToAcesCg(555.0);
        const Vec3 red = wavelengthToAcesCg(650.0);
        const Vec3 blue = wavelengthToAcesCg(450.0);
        CHECK(green[1] > green[0] && green[1] > green[2]);
        CHECK(red[0] > red[1] && red[0] > red[2]);
        CHECK(blue[2] > blue[0] && blue[2] > blue[1]);
        // Outside the table there is no light.
        const Vec3 zero{};
        CHECK(wavelengthToAcesCg(200.0) == zero);
        // The sum over all wavelengths is the equal-energy light.
        for (const StandardObserver observer : Observers) {
            Vec3 sum{};
            for (int nm = 360; nm <= 830; ++nm) {
                const Vec3 rgb = wavelengthToAcesCg(static_cast<double>(nm), observer);
                for (size_t c = 0; c < 3; ++c) sum[c] += rgb[c];
            }
            CHECK(nearVec(sum, integrateSpectrumToAcesCg(EqualEnergySpectrum{}, observer),
                1.0e-9));
        }
        return true;
    }

    bool testFactorIntegrator() {
        const auto one = [](double) { return 1.0; };
        const auto grey = [](double) { return 0.18; };
        // A smooth band centred on 600 nm.
        const auto band = [](double nm) {
            const double t = (nm - 600.0) / 40.0;
            return 0.05 + 0.9 * std::exp(-0.5 * t * t);
        };
        const auto sum = [&](double nm) { return grey(nm) + band(nm); };

        for (const StandardObserver observer : Observers) {
            // A perfect reflector is RGB white under any illuminant.
            CHECK(nearVec(integrateFactorToAcesCg(one, EqualEnergySpectrum{}, observer),
                { 1.0, 1.0, 1.0 }, 1.0e-12));
            CHECK(nearVec(integrateFactorToAcesCg(one, BlackbodySpectrum{ 3000.0 },
                observer), { 1.0, 1.0, 1.0 }, 1.0e-12));
            CHECK(nearVec(integrateFactorToAcesCg(grey, BlackbodySpectrum{ 6500.0 },
                observer), { 0.18, 0.18, 0.18 }, 1.0e-12));
            CHECK(nearVec(integrateFactorToAcesCg(one, D65Spectrum{}, observer),
                { 1.0, 1.0, 1.0 }, 1.0e-12));

            // Linear in the factor.
            const Vec3 a = integrateFactorToAcesCg(grey, EqualEnergySpectrum{}, observer);
            const Vec3 b = integrateFactorToAcesCg(band, EqualEnergySpectrum{}, observer);
            const Vec3 both = integrateFactorToAcesCg(sum, EqualEnergySpectrum{}, observer);
            CHECK(nearVec(both, { a[0] + b[0], a[1] + b[1], a[2] + b[2] }, 1.0e-12));

            // An orange band is red-dominant, and stays within [0, 1] in luminance.
            CHECK(b[0] > b[1] && b[1] > b[2]);
            const double luminance = acesCgLuminance(b);
            CHECK(luminance > 0.05 && luminance < 0.95);

            // Step convergence of a smooth factor. Between table rows the colour
            // matching is interpolated linearly, so the two step sizes differ at
            // second order: measured 2.5e-5 for this band.
            const Vec3 fine = integrateFactorToAcesCg(band, EqualEnergySpectrum{}, observer,
                { 360.0, 830.0, 0.1 });
            CHECK(nearVec(b, fine, 1.0e-4));
        }
        // An illuminant with no visible energy gives black, not NaN.
        const Vec3 zero{};
        CHECK(integrateFactorToAcesCg(one, [](double) { return 0.0; }) == zero);
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "CIE tables", testTables },
        { "CIE illuminant D65", testD65Spectrum },
        { "colour matching lookup", testColorMatching },
        { "sample count", testSampleCount },
        { "Planck's law", testPlanck },
        { "equal-energy white", testEqualEnergyWhite },
        { "CIE illuminant A", testIlluminantA },
        { "Planckian locus", testPlanckianLocus },
        { "step convergence", testStepConvergence },
        { "light projection", testLightProjection },
        { "blackbody colour", testBlackbodyColor },
        { "blackbody tint", testBlackbodyTint },
        { "blackbody luminance", testBlackbodyLuminance },
        { "single wavelengths", testWavelengthColor },
        { "reflectance integrator", testFactorIntegrator },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
