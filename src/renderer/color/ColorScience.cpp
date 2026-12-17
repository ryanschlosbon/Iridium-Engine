#include "renderer/color/ColorScience.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Iridium::Color {

    namespace {

        constexpr double Pi = std::numbers::pi;
        constexpr double DegreesPerRadian = 180.0 / Pi;

        [[nodiscard]] double radians(double degrees) noexcept {
            return degrees / DegreesPerRadian;
        }

        [[nodiscard]] double wrapDegrees(double degrees) noexcept {
            double wrapped = std::fmod(degrees, 360.0);
            if (wrapped < 0.0) wrapped += 360.0;
            return wrapped >= 360.0 ? 0.0 : wrapped;
        }

        // Cone-response matrices for von Kries adaptation.
        constexpr Mat3 BradfordCone{ { {
            { 0.8951, 0.2664, -0.1614 },
            { -0.7502, 1.7135, 0.0367 },
            { 0.0389, -0.0685, 1.0296 },
        } } };
        constexpr Mat3 Cat02Cone{ { {
            { 0.7328, 0.4296, -0.1624 },
            { -0.7036, 1.6975, 0.0061 },
            { 0.0030, 0.0136, 0.9834 },
        } } };

        // BT.2100 ICtCp: linear Rec.2020 -> LMS, and PQ-encoded L'M'S' -> ICtCp.
        constexpr Mat3 IctcpRgbToLms{ { {
            { 1688.0 / 4096.0, 2146.0 / 4096.0, 262.0 / 4096.0 },
            { 683.0 / 4096.0, 2951.0 / 4096.0, 462.0 / 4096.0 },
            { 99.0 / 4096.0, 309.0 / 4096.0, 3688.0 / 4096.0 },
        } } };
        constexpr Mat3 IctcpLmsToIctcp{ { {
            { 2048.0 / 4096.0, 2048.0 / 4096.0, 0.0 },
            { 6610.0 / 4096.0, -13613.0 / 4096.0, 7003.0 / 4096.0 },
            { 17933.0 / 4096.0, -17390.0 / 4096.0, -543.0 / 4096.0 },
        } } };

        // Ottosson (2020), "A perceptual color space for image processing",
        // matrices as revised 2021-01-25.
        constexpr Mat3 OklabXyzToLms{ { {
            { 0.8189330101, 0.3618667424, -0.1288597137 },
            { 0.0329845436, 0.9293118715, 0.0361456387 },
            { 0.0482003018, 0.2643662691, 0.6338517070 },
        } } };
        constexpr Mat3 OklabLmsToLab{ { {
            { 0.2104542553, 0.7936177850, -0.0040720468 },
            { 1.9779984951, -2.4285922050, 0.4505937099 },
            { 0.0259040371, 0.7827717662, -0.8086757660 },
        } } };
        // Ottosson's direct linear sRGB -> LMS matrix.
        constexpr Mat3 OklabSrgbToLms{ { {
            { 0.4122214708, 0.5363325363, 0.0514459929 },
            { 0.2119034982, 0.6806995451, 0.1073969566 },
            { 0.0883024619, 0.2817188376, 0.6299787005 },
        } } };

        // CIE constants (exact rational forms of 0.008856 and 903.3).
        constexpr double LabEpsilon = 216.0 / 24389.0;
        constexpr double LabKappa = 24389.0 / 27.0;

        [[nodiscard]] double labF(double t) noexcept {
            return t > LabEpsilon ? std::cbrt(t) : (LabKappa * t + 16.0) / 116.0;
        }

        [[nodiscard]] double labFInverse(double f) noexcept {
            const double cubed = f * f * f;
            return cubed > LabEpsilon ? cubed : (116.0 * f - 16.0) / LabKappa;
        }

        // ACEScct / ACEScc constants (S-2016-001, S-2014-003).
        constexpr double AcesCctXBreak = 0.0078125;
        constexpr double AcesCctYBreak = 0.155251141552511;
        constexpr double AcesCctA = 10.5402377416545;
        constexpr double AcesCctB = 0.0729055341958355;
        constexpr double AcesLogMaxHalf = 65504.0;

        [[nodiscard]] double acesLogEncode(double linear) noexcept {
            return (std::log2(linear) + 9.72) / 17.52;
        }

        [[nodiscard]] double acesLogDecode(double encoded) noexcept {
            return std::exp2(encoded * 17.52 - 9.72);
        }

        // BT.2100 HLG constants.
        constexpr double HlgA = 0.17883277;
        constexpr double HlgB = 1.0 - 4.0 * HlgA;
        const double HlgC = 0.5 - HlgA * std::log(4.0 * HlgA);

    } // namespace

    // ------------------------------------------------------------ matrices

    Vec3 multiply(const Mat3& matrix, const Vec3& value) noexcept {
        Vec3 result{};
        for (size_t row = 0; row < 3; ++row) {
            result[row] = matrix.rows[row][0] * value[0] +
                matrix.rows[row][1] * value[1] + matrix.rows[row][2] * value[2];
        }
        return result;
    }

    Mat3 multiply(const Mat3& left, const Mat3& right) noexcept {
        Mat3 result{};
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column) {
                result.rows[row][column] = left.rows[row][0] * right.rows[0][column] +
                    left.rows[row][1] * right.rows[1][column] +
                    left.rows[row][2] * right.rows[2][column];
            }
        }
        return result;
    }

    Mat3 identityMatrix() noexcept {
        return { { { { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 }, { 0.0, 0.0, 1.0 } } } };
    }

    Mat3 inverse(const Mat3& matrix) noexcept {
        const auto& m = matrix.rows;
        const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
        const double c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2];
        const double c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
        const double determinant = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
        if (!std::isfinite(determinant) || determinant == 0.0) return identityMatrix();
        const double s = 1.0 / determinant;
        Mat3 result{};
        result.rows[0] = { c00 * s, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * s,
            (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * s };
        result.rows[1] = { c01 * s, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * s,
            (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * s };
        result.rows[2] = { c02 * s, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * s,
            (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * s };
        return result;
    }

    // ------------------------------------------------------------ chromaticities

    Vec3 xyToXyz(Xy chromaticity, double luminance) noexcept {
        if (chromaticity.y == 0.0) return {};
        const double scale = luminance / chromaticity.y;
        return { chromaticity.x * scale, luminance,
            (1.0 - chromaticity.x - chromaticity.y) * scale };
    }

    Vec3 xyYToXyz(const Vec3& xyY) noexcept {
        return xyToXyz({ xyY[0], xyY[1] }, xyY[2]);
    }

    Vec3 xyzToXyY(const Vec3& xyz, Xy blackChromaticity) noexcept {
        const double sum = xyz[0] + xyz[1] + xyz[2];
        if (sum == 0.0) return { blackChromaticity.x, blackChromaticity.y, 0.0 };
        return { xyz[0] / sum, xyz[1] / sum, xyz[1] };
    }

    Mat3 rgbToXyzMatrix(const ColorPrimaries& primaries) noexcept {
        const Vec3 r = xyToXyz(primaries.red);
        const Vec3 g = xyToXyz(primaries.green);
        const Vec3 b = xyToXyz(primaries.blue);
        const Mat3 columns{ { { { r[0], g[0], b[0] }, { r[1], g[1], b[1] },
            { r[2], g[2], b[2] } } } };
        const Vec3 scale = multiply(inverse(columns), xyToXyz(primaries.white));
        Mat3 result = columns;
        for (auto& row : result.rows) {
            for (size_t column = 0; column < 3; ++column) row[column] *= scale[column];
        }
        return result;
    }

    Mat3 xyzToRgbMatrix(const ColorPrimaries& primaries) noexcept {
        return inverse(rgbToXyzMatrix(primaries));
    }

    // ------------------------------------------------------------ adaptation

    Mat3 chromaticAdaptationMatrix(const Vec3& sourceWhiteXyz,
        const Vec3& destinationWhiteXyz, AdaptationMethod method) noexcept {
        if (method == AdaptationMethod::None) return identityMatrix();
        const Mat3& cone = method == AdaptationMethod::Cat02 ? Cat02Cone : BradfordCone;
        const Vec3 source = multiply(cone, sourceWhiteXyz);
        const Vec3 destination = multiply(cone, destinationWhiteXyz);
        Mat3 scale{};
        for (size_t i = 0; i < 3; ++i) {
            scale.rows[i][i] = source[i] != 0.0 ? destination[i] / source[i] : 1.0;
        }
        return multiply(inverse(cone), multiply(scale, cone));
    }

    Mat3 chromaticAdaptationMatrix(Xy sourceWhite, Xy destinationWhite,
        AdaptationMethod method) noexcept {
        return chromaticAdaptationMatrix(xyToXyz(sourceWhite), xyToXyz(destinationWhite),
            method);
    }

    Mat3 rgbToRgbMatrix(const ColorPrimaries& source, const ColorPrimaries& destination,
        AdaptationMethod method) noexcept {
        const bool sameWhite = source.white.x == destination.white.x &&
            source.white.y == destination.white.y;
        const Mat3 adaptation = sameWhite ? identityMatrix()
            : chromaticAdaptationMatrix(source.white, destination.white, method);
        return multiply(xyzToRgbMatrix(destination),
            multiply(adaptation, rgbToXyzMatrix(source)));
    }

    // ------------------------------------------------------------ CIELAB / CIEDE2000

    Vec3 xyzToLab(const Vec3& xyz, const Vec3& whiteXyz) noexcept {
        const double fx = labF(xyz[0] / whiteXyz[0]);
        const double fy = labF(xyz[1] / whiteXyz[1]);
        const double fz = labF(xyz[2] / whiteXyz[2]);
        return { 116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz) };
    }

    Vec3 labToXyz(const Vec3& lab, const Vec3& whiteXyz) noexcept {
        const double fy = (lab[0] + 16.0) / 116.0;
        const double fx = fy + lab[1] / 500.0;
        const double fz = fy - lab[2] / 200.0;
        const double yRatio = lab[0] > LabKappa * LabEpsilon
            ? fy * fy * fy : lab[0] / LabKappa;
        return { labFInverse(fx) * whiteXyz[0], yRatio * whiteXyz[1],
            labFInverse(fz) * whiteXyz[2] };
    }

    Vec3 labToLch(const Vec3& lab) noexcept {
        const double chroma = std::hypot(lab[1], lab[2]);
        const double hue = chroma == 0.0 ? 0.0
            : wrapDegrees(std::atan2(lab[2], lab[1]) * DegreesPerRadian);
        return { lab[0], chroma, hue };
    }

    Vec3 lchToLab(const Vec3& lch) noexcept {
        const double h = radians(lch[2]);
        return { lch[0], lch[1] * std::cos(h), lch[1] * std::sin(h) };
    }

    double deltaE2000(const Vec3& lab1, const Vec3& lab2, double kL, double kC,
        double kH) noexcept {
        constexpr double Pow25To7 = 6103515625.0; // 25^7
        const double c1 = std::hypot(lab1[1], lab1[2]);
        const double c2 = std::hypot(lab2[1], lab2[2]);
        const double cMean = 0.5 * (c1 + c2);
        const double cMean7 = std::pow(cMean, 7.0);
        const double g = 0.5 * (1.0 - std::sqrt(cMean7 / (cMean7 + Pow25To7)));
        const double a1 = (1.0 + g) * lab1[1];
        const double a2 = (1.0 + g) * lab2[1];
        const double c1p = std::hypot(a1, lab1[2]);
        const double c2p = std::hypot(a2, lab2[2]);
        const double h1p = c1p == 0.0 ? 0.0
            : wrapDegrees(std::atan2(lab1[2], a1) * DegreesPerRadian);
        const double h2p = c2p == 0.0 ? 0.0
            : wrapDegrees(std::atan2(lab2[2], a2) * DegreesPerRadian);

        const double deltaL = lab2[0] - lab1[0];
        const double deltaC = c2p - c1p;
        const bool achromatic = c1p * c2p == 0.0;
        double deltaHue = 0.0;
        if (!achromatic) {
            deltaHue = h2p - h1p;
            if (deltaHue > 180.0) deltaHue -= 360.0;
            else if (deltaHue < -180.0) deltaHue += 360.0;
        }
        const double deltaH = 2.0 * std::sqrt(c1p * c2p) * std::sin(radians(0.5 * deltaHue));

        const double lMean = 0.5 * (lab1[0] + lab2[0]);
        const double cMeanP = 0.5 * (c1p + c2p);
        double hMean = h1p + h2p;
        if (!achromatic) {
            if (std::abs(h1p - h2p) <= 180.0) hMean *= 0.5;
            else if (h1p + h2p < 360.0) hMean = 0.5 * (h1p + h2p + 360.0);
            else hMean = 0.5 * (h1p + h2p - 360.0);
        }
        const double t = 1.0 - 0.17 * std::cos(radians(hMean - 30.0)) +
            0.24 * std::cos(radians(2.0 * hMean)) +
            0.32 * std::cos(radians(3.0 * hMean + 6.0)) -
            0.20 * std::cos(radians(4.0 * hMean - 63.0));
        const double deltaTheta = 30.0 * std::exp(-std::pow((hMean - 275.0) / 25.0, 2.0));
        const double cMeanP7 = std::pow(cMeanP, 7.0);
        const double rC = 2.0 * std::sqrt(cMeanP7 / (cMeanP7 + Pow25To7));
        const double lOffset = (lMean - 50.0) * (lMean - 50.0);
        const double sL = 1.0 + 0.015 * lOffset / std::sqrt(20.0 + lOffset);
        const double sC = 1.0 + 0.045 * cMeanP;
        const double sH = 1.0 + 0.015 * cMeanP * t;
        const double rT = -std::sin(radians(2.0 * deltaTheta)) * rC;
        const double termL = deltaL / (kL * sL);
        const double termC = deltaC / (kC * sC);
        const double termH = deltaH / (kH * sH);
        return std::sqrt(std::max(0.0, termL * termL + termC * termC + termH * termH +
            rT * termC * termH));
    }

    // ------------------------------------------------------------ ICtCp / Delta E ITP

    Vec3 rec2020NitsToIctcp(const Vec3& rec2020Nits) noexcept {
        const Vec3 lms = multiply(IctcpRgbToLms, rec2020Nits);
        const Vec3 encoded{ encodeSt2084FromNits(lms[0]), encodeSt2084FromNits(lms[1]),
            encodeSt2084FromNits(lms[2]) };
        return multiply(IctcpLmsToIctcp, encoded);
    }

    Vec3 ictcpToRec2020Nits(const Vec3& ictcp) noexcept {
        static const Mat3 lmsFromIctcp = inverse(IctcpLmsToIctcp);
        static const Mat3 rgbFromLms = inverse(IctcpRgbToLms);
        const Vec3 encoded = multiply(lmsFromIctcp, ictcp);
        const Vec3 lms{ decodeSt2084ToNits(encoded[0]), decodeSt2084ToNits(encoded[1]),
            decodeSt2084ToNits(encoded[2]) };
        return multiply(rgbFromLms, lms);
    }

    double deltaEItp(const Vec3& ictcp1, const Vec3& ictcp2) noexcept {
        const double dI = ictcp1[0] - ictcp2[0];
        const double dT = 0.5 * (ictcp1[1] - ictcp2[1]);
        const double dP = ictcp1[2] - ictcp2[2];
        return 720.0 * std::sqrt(dI * dI + dT * dT + dP * dP);
    }

    double ictcpHueDegrees(const Vec3& ictcp) noexcept {
        if (ictcp[1] == 0.0 && ictcp[2] == 0.0) return 0.0;
        return wrapDegrees(std::atan2(ictcp[2], ictcp[1]) * DegreesPerRadian);
    }

    double ictcpChroma(const Vec3& ictcp) noexcept {
        return std::hypot(ictcp[1], ictcp[2]);
    }

    // ------------------------------------------------------------ OKLab

    namespace {
        [[nodiscard]] Vec3 oklabFromLms(const Vec3& lms) noexcept {
            return multiply(OklabLmsToLab,
                Vec3{ std::cbrt(lms[0]), std::cbrt(lms[1]), std::cbrt(lms[2]) });
        }

        [[nodiscard]] Vec3 lmsFromOklab(const Vec3& oklab) noexcept {
            static const Mat3 lmsPrimeFromLab = inverse(OklabLmsToLab);
            const Vec3 p = multiply(lmsPrimeFromLab, oklab);
            return { p[0] * p[0] * p[0], p[1] * p[1] * p[1], p[2] * p[2] * p[2] };
        }
    } // namespace

    Mat3 oklabXyzToLmsMatrix() noexcept { return OklabXyzToLms; }
    Mat3 oklabLmsToLabMatrix() noexcept { return OklabLmsToLab; }

    Vec3 xyzD65ToOklab(const Vec3& xyz) noexcept {
        return oklabFromLms(multiply(OklabXyzToLms, xyz));
    }

    Vec3 oklabToXyzD65(const Vec3& oklab) noexcept {
        static const Mat3 xyzFromLms = inverse(OklabXyzToLms);
        return multiply(xyzFromLms, lmsFromOklab(oklab));
    }

    Vec3 linearSrgbToOklab(const Vec3& linearSrgb) noexcept {
        return oklabFromLms(multiply(OklabSrgbToLms, linearSrgb));
    }

    Vec3 oklabToLinearSrgb(const Vec3& oklab) noexcept {
        static const Mat3 srgbFromLms = inverse(OklabSrgbToLms);
        return multiply(srgbFromLms, lmsFromOklab(oklab));
    }

    // ------------------------------------------------------------ log encodings

    double encodeAcesCct(double linear) noexcept {
        if (std::isnan(linear)) return AcesCctB;
        return linear <= AcesCctXBreak ? AcesCctA * linear + AcesCctB
            : acesLogEncode(linear);
    }

    double decodeAcesCct(double encoded) noexcept {
        if (std::isnan(encoded)) return 0.0;
        if (encoded <= AcesCctYBreak) return (encoded - AcesCctB) / AcesCctA;
        if (encoded < acesLogEncode(AcesLogMaxHalf)) return acesLogDecode(encoded);
        return AcesLogMaxHalf;
    }

    double encodeAcesCc(double linear) noexcept {
        if (std::isnan(linear) || linear <= 0.0) return acesLogEncode(std::exp2(-16.0));
        if (linear < std::exp2(-15.0)) {
            return acesLogEncode(std::exp2(-16.0) + 0.5 * linear);
        }
        return acesLogEncode(linear);
    }

    double decodeAcesCc(double encoded) noexcept {
        if (std::isnan(encoded)) return 0.0;
        if (encoded < (9.72 - 15.0) / 17.52) {
            return (acesLogDecode(encoded) - std::exp2(-16.0)) * 2.0;
        }
        if (encoded < acesLogEncode(AcesLogMaxHalf)) return acesLogDecode(encoded);
        return AcesLogMaxHalf;
    }

    double encodeHlgOetf(double sceneLinear) noexcept {
        if (std::isnan(sceneLinear) || sceneLinear <= 0.0) return 0.0;
        if (sceneLinear <= 1.0 / 12.0) return std::sqrt(3.0 * sceneLinear);
        return HlgA * std::log(12.0 * sceneLinear - HlgB) + HlgC;
    }

    double decodeHlgOetf(double signal) noexcept {
        if (std::isnan(signal) || signal <= 0.0) return 0.0;
        if (signal <= 0.5) return signal * signal / 3.0;
        return (std::exp((signal - HlgC) / HlgA) + HlgB) / 12.0;
    }

    double hueDifferenceDegrees(double a, double b) noexcept {
        double difference = std::fmod(b - a, 360.0);
        if (difference > 180.0) difference -= 360.0;
        else if (difference <= -180.0) difference += 360.0;
        return difference;
    }

} // namespace Iridium::Color
