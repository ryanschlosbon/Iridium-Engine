// M9c C2: ColorScience reference math against published vectors.
//
// Sources:
//   - CIEDE2000: G. Sharma, W. Wu, E. N. Dalal, "The CIEDE2000 color-difference
//     formula: implementation notes, supplementary test data, and mathematical
//     observations", Color Res. Appl. 30(1), 2005, Table 1 (all 34 pairs).
//   - ICtCp: ITU-R BT.2100 matrices and PQ; vectors cross-checked against the
//     colour-science (BSD-3) test suite (RGB_to_ICtCp / XYZ_to_ICtCp, inputs in cd/m^2)
//     and an independent numpy implementation. Delta E ITP per ITU-R BT.2124.
//   - OKLab: B. Ottosson, "A perceptual color space for image processing" (2020),
//     table of XYZ and Oklab pairs (three decimals).
//   - ACES: S-2014-004 (AP0/AP1 NPMs), S-2016-001 (ACEScct), S-2014-003 (ACEScc).
//   - Rec.709 / Rec.2020 luminance rows: IEC 61966-2-1 and ITU-R BT.2020 (4 decimals).
//   - Bradford D65 -> D50: B. Lindbloom's published matrix (whites 0.95047/1.08883 and
//     0.96422/0.82521).

#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"

#include <array>
#include <cmath>
#include <iostream>

namespace {

    using namespace Iridium::Color;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    [[nodiscard]] bool near(double actual, double expected, double tolerance) {
        return std::abs(actual - expected) <= tolerance;
    }

    [[nodiscard]] bool nearVec(const Vec3& actual, const Vec3& expected,
        double tolerance) {
        for (size_t i = 0; i < 3; ++i) {
            if (!near(actual[i], expected[i], tolerance)) {
                std::cerr << "  component " << i << ": " << actual[i] << " expected "
                    << expected[i] << " (tolerance " << tolerance << ")\n";
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool nearMat(const Mat3& actual, const Mat3& expected,
        double tolerance) {
        for (size_t row = 0; row < 3; ++row) {
            if (!nearVec(actual.rows[row], expected.rows[row], tolerance)) {
                std::cerr << "  row " << row << '\n';
                return false;
            }
        }
        return true;
    }

    bool testPrimaryMatrices() {
        // S-2014-004 normalised primary matrices.
        CHECK(nearMat(rgbToXyzMatrix(Primaries::Ap0), Mat3{ { {
            { 0.9525523959, 0.0, 0.0000936786 },
            { 0.3439664498, 0.7281660966, -0.0721325464 },
            { 0.0, 0.0, 1.0088251844 } } } }, 1.0e-9));
        CHECK(nearMat(rgbToXyzMatrix(Primaries::Ap1), Mat3{ { {
            { 0.6624541811, 0.1340042065, 0.1561876870 },
            { 0.2722287168, 0.6740817658, 0.0536895174 },
            { -0.0055746495, 0.0040607335, 1.0103391003 } } } }, 1.0e-9));
        // Luminance rows (BT.709 / BT.2020 luma coefficients, four decimals).
        CHECK(nearVec(rgbToXyzMatrix(Primaries::Rec709).rows[1],
            { 0.2126, 0.7152, 0.0722 }, 5.0e-5));
        CHECK(nearVec(rgbToXyzMatrix(Primaries::Rec2020).rows[1],
            { 0.2627, 0.6780, 0.0593 }, 5.0e-5));
        // IEC 61966-2-1 sRGB matrix (four decimals).
        CHECK(nearMat(rgbToXyzMatrix(Primaries::Rec709), Mat3{ { {
            { 0.4124, 0.3576, 0.1805 }, { 0.2126, 0.7152, 0.0722 },
            { 0.0193, 0.1192, 0.9505 } } } }, 5.0e-5));
        // Whites map to the white XYZ, and inverses round-trip.
        for (const ColorPrimaries& primaries : { Primaries::Ap0, Primaries::Ap1,
            Primaries::Rec709, Primaries::P3D65, Primaries::Rec2020 }) {
            CHECK(nearVec(multiply(rgbToXyzMatrix(primaries), Vec3{ 1.0, 1.0, 1.0 }),
                xyToXyz(primaries.white), 1.0e-12));
            CHECK(nearMat(multiply(rgbToXyzMatrix(primaries), xyzToRgbMatrix(primaries)),
                identityMatrix(), 1.0e-12));
        }
        // xyY round trip and black handling.
        const Vec3 xyz{ 0.20654008, 0.12197225, 0.05136952 };
        CHECK(nearVec(xyYToXyz(xyzToXyY(xyz)), xyz, 1.0e-15));
        CHECK(nearVec(xyzToXyY({ 0.0, 0.0, 0.0 }), { 0.3127, 0.3290, 0.0 }, 0.0));
        return true;
    }

    bool testAdaptation() {
        // Lindbloom's Bradford D65 -> D50.
        CHECK(nearMat(chromaticAdaptationMatrix(Vec3{ 0.95047, 1.0, 1.08883 },
            Vec3{ 0.96422, 1.0, 0.82521 }, AdaptationMethod::Bradford), Mat3{ { {
            { 1.0478112, 0.0228866, -0.0501270 },
            { 0.0295424, 0.9904844, -0.0170491 },
            { -0.0092345, 0.0150436, 0.7521316 } } } }, 1.0e-7));
        // Adaptation maps the source white to the destination white, both methods.
        for (const AdaptationMethod method :
            { AdaptationMethod::Bradford, AdaptationMethod::Cat02 }) {
            CHECK(nearVec(multiply(chromaticAdaptationMatrix(Whites::D65, Whites::AcesD60,
                method), xyToXyz(Whites::D65)), xyToXyz(Whites::AcesD60), 1.0e-12));
        }
        CHECK(nearMat(chromaticAdaptationMatrix(Whites::D65, Whites::D50,
            AdaptationMethod::None), identityMatrix(), 0.0));
        // The derived Rec.709 (D65) -> ACEScg (D60, Bradford) matrix reproduces the
        // frozen SceneColor coefficients that the shaders share.
        const Mat3 derived = rgbToRgbMatrix(Primaries::Rec709, Primaries::Ap1);
        for (size_t column = 0; column < 3; ++column) {
            Vec3 unit{};
            unit[column] = 1.0;
            CHECK(nearVec(multiply(derived, unit), toVec3(linearSrgbToAcesCg(toRgb(unit))),
                2.0e-9));
        }
        // CAT02 and Bradford through ICtCp (colour-science XYZ_to_ICtCp, D50 source).
        const Vec3 xyz{ 0.20654008, 0.12197225, 0.05136952 };
        const Mat3 xyzToRec2020 = xyzToRgbMatrix(Primaries::Rec2020);
        const Vec3 cat02 = rec2020NitsToIctcp(multiply(xyzToRec2020, multiply(
            chromaticAdaptationMatrix(Whites::D50, Whites::D65, AdaptationMethod::Cat02),
            xyz)));
        CHECK(nearVec(cat02, { 0.06792437, 0.00452089, 0.05514480 }, 2.0e-8));
        const Vec3 bradford = rec2020NitsToIctcp(multiply(xyzToRec2020, multiply(
            chromaticAdaptationMatrix(Whites::D50, Whites::D65,
                AdaptationMethod::Bradford), xyz)));
        CHECK(nearVec(bradford, { 0.06783951, 0.00476111, 0.05523093 }, 2.0e-8));
        return true;
    }

    bool testLab() {
        const Vec3 d65 = xyToXyz(Whites::D65);
        CHECK(nearVec(xyzToLab(d65, d65), { 100.0, 0.0, 0.0 }, 1.0e-12));
        // L* = 50 is Y = (66/116)^3.
        CHECK(near(labToXyz({ 50.0, 0.0, 0.0 }, d65)[1], std::pow(66.0 / 116.0, 3.0),
            1.0e-15));
        // Round trips across the linear toe and the cube-root branch.
        for (const Vec3& lab : { Vec3{ 2.0, 0.08, -1.1 }, Vec3{ 37.54, 14.37, 14.92 },
            Vec3{ 81.8, 2.67, 80.41 }, Vec3{ 49.57, -29.71, -28.32 } }) {
            CHECK(nearVec(xyzToLab(labToXyz(lab, d65), d65), lab, 1.0e-10));
        }
        const Vec3 lch = labToLch({ 50.0, 0.0, -10.0 });
        CHECK(nearVec(lch, { 50.0, 10.0, 270.0 }, 1.0e-12));
        CHECK(nearVec(lchToLab(lch), { 50.0, 0.0, -10.0 }, 1.0e-12));
        return true;
    }

    bool testCiede2000() {
        struct Pair { Vec3 lab1; Vec3 lab2; double expected; };
        constexpr std::array<Pair, 34> sharma{ {
            { { 50.0000, 2.6772, -79.7751 }, { 50.0000, 0.0000, -82.7485 }, 2.0425 },
            { { 50.0000, 3.1571, -77.2803 }, { 50.0000, 0.0000, -82.7485 }, 2.8615 },
            { { 50.0000, 2.8361, -74.0200 }, { 50.0000, 0.0000, -82.7485 }, 3.4412 },
            { { 50.0000, -1.3802, -84.2814 }, { 50.0000, 0.0000, -82.7485 }, 1.0000 },
            { { 50.0000, -1.1848, -84.8006 }, { 50.0000, 0.0000, -82.7485 }, 1.0000 },
            { { 50.0000, -0.9009, -85.5211 }, { 50.0000, 0.0000, -82.7485 }, 1.0000 },
            { { 50.0000, 0.0000, 0.0000 }, { 50.0000, -1.0000, 2.0000 }, 2.3669 },
            { { 50.0000, -1.0000, 2.0000 }, { 50.0000, 0.0000, 0.0000 }, 2.3669 },
            { { 50.0000, 2.4900, -0.0010 }, { 50.0000, -2.4900, 0.0009 }, 7.1792 },
            { { 50.0000, 2.4900, -0.0010 }, { 50.0000, -2.4900, 0.0010 }, 7.1792 },
            { { 50.0000, 2.4900, -0.0010 }, { 50.0000, -2.4900, 0.0011 }, 7.2195 },
            { { 50.0000, 2.4900, -0.0010 }, { 50.0000, -2.4900, 0.0012 }, 7.2195 },
            { { 50.0000, -0.0010, 2.4900 }, { 50.0000, 0.0009, -2.4900 }, 4.8045 },
            { { 50.0000, -0.0010, 2.4900 }, { 50.0000, 0.0010, -2.4900 }, 4.8045 },
            { { 50.0000, -0.0010, 2.4900 }, { 50.0000, 0.0011, -2.4900 }, 4.7461 },
            { { 50.0000, 2.5000, 0.0000 }, { 50.0000, 0.0000, -2.5000 }, 4.3065 },
            { { 50.0000, 2.5000, 0.0000 }, { 73.0000, 25.0000, -18.0000 }, 27.1492 },
            { { 50.0000, 2.5000, 0.0000 }, { 61.0000, -5.0000, 29.0000 }, 22.8977 },
            { { 50.0000, 2.5000, 0.0000 }, { 56.0000, -27.0000, -3.0000 }, 31.9030 },
            { { 50.0000, 2.5000, 0.0000 }, { 58.0000, 24.0000, 15.0000 }, 19.4535 },
            { { 50.0000, 2.5000, 0.0000 }, { 50.0000, 3.1736, 0.5854 }, 1.0000 },
            { { 50.0000, 2.5000, 0.0000 }, { 50.0000, 3.2972, 0.0000 }, 1.0000 },
            { { 50.0000, 2.5000, 0.0000 }, { 50.0000, 1.8634, 0.5757 }, 1.0000 },
            { { 50.0000, 2.5000, 0.0000 }, { 50.0000, 3.2592, 0.3350 }, 1.0000 },
            { { 60.2574, -34.0099, 36.2677 }, { 60.4626, -34.1751, 39.4387 }, 1.2644 },
            { { 63.0109, -31.0961, -5.8663 }, { 62.8187, -29.7946, -4.0864 }, 1.2630 },
            { { 61.2901, 3.7196, -5.3901 }, { 61.4292, 2.2480, -4.9620 }, 1.8731 },
            { { 35.0831, -44.1164, 3.7933 }, { 35.0232, -40.0716, 1.5901 }, 1.8645 },
            { { 22.7233, 20.0904, -46.6940 }, { 23.0331, 14.9730, -42.5619 }, 2.0373 },
            { { 36.4612, 47.8580, 18.3852 }, { 36.2715, 50.5065, 21.2231 }, 1.4146 },
            { { 90.8027, -2.0831, 1.4410 }, { 91.1528, -1.6435, 0.0447 }, 1.4441 },
            { { 90.9257, -0.5406, -0.9208 }, { 88.6381, -0.8985, -0.7239 }, 1.5381 },
            { { 6.7747, -0.2908, -2.4247 }, { 5.8714, -0.0985, -2.2286 }, 0.6377 },
            { { 2.0776, 0.0795, -1.1350 }, { 0.9033, -0.0636, -0.5514 }, 0.9082 },
        } };
        size_t index = 0;
        for (const Pair& pair : sharma) {
            ++index;
            const double forward = deltaE2000(pair.lab1, pair.lab2);
            const double backward = deltaE2000(pair.lab2, pair.lab1);
            // The published values are rounded to four decimals.
            if (!near(forward, pair.expected, 5.0e-5 + 1.0e-9) ||
                !near(forward, backward, 1.0e-12)) {
                std::cerr << "CIEDE2000 pair " << index << ": " << forward << " / "
                    << backward << " expected " << pair.expected << '\n';
                return false;
            }
        }
        CHECK(deltaE2000({ 40.0, 10.0, -5.0 }, { 40.0, 10.0, -5.0 }) == 0.0);
        return true;
    }

    bool testIctcp() {
        // colour-science RGB_to_ICtCp vectors; L_p = 10000, 1000 and 4000 correspond
        // to absolute inputs x1, x10 and x2.5 cd/m^2.
        const Vec3 rgb{ 0.45620519, 0.03081071, 0.04091952 };
        CHECK(nearVec(rec2020NitsToIctcp(rgb),
            { 0.07351364, 0.00475253, 0.09351596 }, 1.0e-8));
        CHECK(nearVec(rec2020NitsToIctcp({ rgb[0] * 10.0, rgb[1] * 10.0, rgb[2] * 10.0 }),
            { 0.17079612, 0.00485580, 0.17431356 }, 1.0e-8));
        CHECK(nearVec(rec2020NitsToIctcp({ rgb[0] * 2.5, rgb[1] * 2.5, rgb[2] * 2.5 }),
            { 0.10516931, 0.00514031, 0.12318730 }, 1.0e-8));
        // XYZ_to_ICtCp (D65, no adaptation).
        const Vec3 xyz{ 0.20654008, 0.12197225, 0.05136952 };
        CHECK(nearVec(rec2020NitsToIctcp(multiply(xyzToRgbMatrix(Primaries::Rec2020), xyz)),
            { 0.06858097, -0.00283842, 0.06020983 }, 2.0e-8));
        // Neutrals: Ct = Cp = 0 and I = PQ(Y). ST 2084 reference levels.
        for (const double nits : { 0.0, 0.1, 100.0, 203.0, 1000.0, 10000.0 }) {
            const Vec3 neutral = rec2020NitsToIctcp({ nits, nits, nits });
            CHECK(near(neutral[1], 0.0, 1.0e-12) && near(neutral[2], 0.0, 1.0e-12));
            CHECK(near(neutral[0], encodeSt2084FromNits(nits), 1.0e-12));
        }
        CHECK(near(rec2020NitsToIctcp({ 100.0, 100.0, 100.0 })[0], 0.508078, 1.0e-6));
        CHECK(near(rec2020NitsToIctcp({ 203.0, 203.0, 203.0 })[0], 0.580689, 1.0e-6));
        CHECK(near(rec2020NitsToIctcp({ 1000.0, 1000.0, 1000.0 })[0], 0.751827, 1.0e-6));
        CHECK(near(rec2020NitsToIctcp({ 10000.0, 10000.0, 10000.0 })[0], 1.0, 1.0e-12));
        // Round trips.
        for (const Vec3& nits : { rgb, Vec3{ 203.0, 180.0, 20.0 },
            Vec3{ 0.05, 2.0, 900.0 }, Vec3{ 4000.0, 1.0, 1.0 } }) {
            const Vec3 back = ictcpToRec2020Nits(rec2020NitsToIctcp(nits));
            for (size_t i = 0; i < 3; ++i) {
                CHECK(near(back[i], nits[i], 1.0e-9 * std::max(1.0, nits[i])));
            }
        }
        // BT.2124: 720 x Euclidean distance in (I, 0.5 Ct, Cp).
        CHECK(near(deltaEItp({ 0.5, 0.0, 0.0 }, { 0.5 + 1.0 / 720.0, 0.0, 0.0 }), 1.0,
            1.0e-12));
        CHECK(near(deltaEItp({ 0.5, 0.0, 0.0 }, { 0.5, 2.0 / 720.0, 0.0 }), 1.0, 1.0e-12));
        CHECK(near(deltaEItp({ 0.5, 0.0, 0.0 }, { 0.5, 0.0, 1.0 / 720.0 }), 1.0, 1.0e-12));
        CHECK(near(deltaEItp({ 0.4, 0.01, -0.02 }, { 0.41, 0.03, 0.0 }),
            720.0 * std::sqrt(1.0e-4 + 1.0e-4 + 4.0e-4), 1.0e-9));
        CHECK(near(ictcpHueDegrees({ 0.5, 0.0, 0.1 }), 90.0, 1.0e-12));
        CHECK(near(ictcpChroma({ 0.5, 0.03, 0.04 }), 0.05, 1.0e-15));
        return true;
    }

    bool testOklab() {
        struct Example { Vec3 xyz; Vec3 oklab; };
        constexpr std::array<Example, 4> table{ {
            { { 0.950, 1.000, 1.089 }, { 1.000, 0.000, 0.000 } },
            { { 1.000, 0.000, 0.000 }, { 0.450, 1.236, -0.019 } },
            { { 0.000, 1.000, 0.000 }, { 0.922, -0.671, 0.263 } },
            { { 0.000, 0.000, 1.000 }, { 0.153, -1.415, -0.449 } },
        } };
        for (const Example& example : table) {
            CHECK(nearVec(xyzD65ToOklab(example.xyz), example.oklab, 5.0e-4 + 1.0e-6));
            CHECK(nearVec(oklabToXyzD65(xyzD65ToOklab(example.xyz)), example.xyz, 1.0e-9));
        }
        // sRGB white is the OKLab white; both entry points agree.
        CHECK(nearVec(linearSrgbToOklab({ 1.0, 1.0, 1.0 }), { 1.0, 0.0, 0.0 }, 1.0e-4));
        const Vec3 srgb{ 0.8, 0.2, 0.05 };
        const Vec3 viaXyz = xyzD65ToOklab(multiply(rgbToXyzMatrix(Primaries::Rec709), srgb));
        CHECK(nearVec(linearSrgbToOklab(srgb), viaXyz, 2.0e-4));
        CHECK(nearVec(oklabToLinearSrgb(linearSrgbToOklab(srgb)), srgb, 1.0e-9));
        // Scale equivariance: exposure changes L and C by cbrt(k), never hue.
        const Vec3 base = oklabToOklch(linearSrgbToOklab(srgb));
        const Vec3 scaled = oklabToOklch(linearSrgbToOklab({ srgb[0] * 8.0, srgb[1] * 8.0,
            srgb[2] * 8.0 }));
        CHECK(near(scaled[2], base[2], 1.0e-9));
        CHECK(near(scaled[0], 2.0 * base[0], 1.0e-9) && near(scaled[1], 2.0 * base[1], 1.0e-9));
        CHECK(nearVec(oklchToOklab(base), linearSrgbToOklab(srgb), 1.0e-12));
        return true;
    }

    bool testAcesLog() {
        CHECK(near(encodeAcesCct(0.18), 0.4135884024924423, 1.0e-13));
        CHECK(near(encodeAcesCct(0.0), 0.0729055341958355, 1.0e-15));
        // Continuity at the break point (X_BRK -> Y_BRK).
        CHECK(near(encodeAcesCct(0.0078125), 0.155251141552511, 1.0e-12));
        CHECK(near((std::log2(0.0078125) + 9.72) / 17.52, 0.155251141552511, 1.0e-12));
        CHECK(near(decodeAcesCct(1.0), std::exp2(17.52 - 9.72), 1.0e-9));
        CHECK(decodeAcesCct(2.0) == 65504.0);
        for (const double linear : { -0.01, 0.0, 0.001, 0.0078125, 0.18, 1.0, 16.0,
            1000.0 }) {
            CHECK(near(decodeAcesCct(encodeAcesCct(linear)), linear,
                1.0e-12 * std::max(1.0, linear)));
        }
        CHECK(near(encodeAcesCc(0.18), 0.4135884024924423, 1.0e-13));
        CHECK(near(encodeAcesCc(0.0), (-16.0 + 9.72) / 17.52, 1.0e-13));
        for (const double linear : { 0.00001, 0.18, 1.0, 222.0 }) {
            CHECK(near(decodeAcesCc(encodeAcesCc(linear)), linear,
                1.0e-12 * std::max(1.0, linear)));
        }
        return true;
    }

    bool testHlg() {
        CHECK(near(encodeHlgOetf(1.0 / 12.0), 0.5, 1.0e-12));
        CHECK(near(encodeHlgOetf(1.0), 1.0, 1.0e-6));
        CHECK(encodeHlgOetf(0.0) == 0.0);
        for (const double value : { 0.001, 0.05, 1.0 / 12.0, 0.3, 0.9 }) {
            CHECK(near(decodeHlgOetf(encodeHlgOetf(value)), value, 1.0e-12));
        }
        return true;
    }

    bool testHueDifference() {
        CHECK(near(hueDifferenceDegrees(350.0, 10.0), 20.0, 1.0e-12));
        CHECK(near(hueDifferenceDegrees(10.0, 350.0), -20.0, 1.0e-12));
        CHECK(near(hueDifferenceDegrees(0.0, 180.0), 180.0, 1.0e-12));
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "primary matrices", testPrimaryMatrices },
        { "chromatic adaptation", testAdaptation },
        { "CIELAB", testLab },
        { "CIEDE2000 (Sharma 34 pairs)", testCiede2000 },
        { "ICtCp and Delta E ITP", testIctcp },
        { "OKLab", testOklab },
        { "ACEScct / ACEScc", testAcesLog },
        { "HLG OETF", testHlg },
        { "hue difference", testHueDifference },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
