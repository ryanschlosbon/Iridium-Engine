// Engine-owned ACES 2.0 Output Transform.
//
// Algorithm: the Academy Color Encoding System (ACES) 2.0 Output Transform, as
// specified by the Academy reference implementation (aces-core,
// lib/Lib.Academy.OutputTransform.ctl and lib/Lib.Academy.Tonescale.ctl, commit
// 2d7af39344725aaa8ac3bf1746693c9a1d6c4792; aces-output commit
// aab74723f76728c37345ed01e51ebb24fb1f2f1f; package v2.0.0+2025.04.04).
// Copyright (c) 2015 Academy of Motion Picture Arts and Sciences (A.M.P.A.S.).
// Portions contributed by others as indicated. All rights reserved. Used under the
// "License Terms for Academy Color Encoding System Components"; see
// THIRD_PARTY_NOTICES for the full terms and the Disclaimer of Warranty.
//
// This is an independent C++20 implementation of that algorithm. The pinned LUTs it
// is tested against were produced by OpenColorIO 2.4.2's built-in; OpenColorIO's
// BSD-3-Clause ACES2 sources were read only to confirm where its float32 evaluation
// order and table construction differ from the CTL (noted below as "oracle"), so the
// engine reproduces the pinned nodes. No OpenColorIO code is linked.
//
// Precision choices matched to the oracle (all float32 unless stated):
//  - colour-space matrices derived from xy in double, rounded to float; 3x3
//    inverses in double;
//  - 360 + 2 entry hue tables: reach M sampled at integer hues; a non-uniform hue
//    table that lands exactly on the limiting-gamut and reach corners; cusp search
//    by bisection along the RGB cube edges to 1e-7; upper-hull gamma by a 0.4 step
//    scan then bisection to 1e-5 against five test points;
//  - hue-interval search restricted to the measured hue-linearity range, with the
//    interpolation weight normalised by the interval width (the CTL assumes 1 degree);
//  - chroma-compression norm from the 3rd-order cosine series;
//  - tonescale evaluated from the achromatic response A (not J);
//  - a hue of exactly 360 after wrapping is folded to 0 (the oracle would index one
//    past its table).

#include "renderer/color/Aces2.h"

#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Iridium::Color {

namespace {

    using F2 = std::array<float, 2>;
    using F3 = std::array<float, 3>;
    using M3f = std::array<float, 9>; // row-major
    using M3d = std::array<double, 9>;

    struct XyD { double x; double y; };
    struct PrimariesD { XyD r; XyD g; XyD b; XyD w; };

    constexpr float Pi = 3.14159265358979f;
    constexpr float HueLimit = 360.0f;

    // Hue tables: 360 nominal entries at [1, 360], wrap copies at 0 and 361.
    constexpr unsigned NominalSize = 360;
    constexpr unsigned TotalSize = NominalSize + 2;
    constexpr unsigned FirstNominal = 1;
    constexpr unsigned LastNominal = NominalSize;
    constexpr unsigned LowerWrap = 0;
    constexpr unsigned UpperWrap = NominalSize + 1;

    // Viewing conditions and model constants (Lib.Academy.OutputTransform.ctl).
    constexpr float ReferenceLuminance = 100.0f;
    constexpr float AdaptingLuminance = 100.0f; // L_A
    constexpr float BackgroundLuminance = 20.0f; // Y_b
    constexpr F3 DimSurround{ 0.9f, 0.59f, 0.9f }; // F, c, Nc
    constexpr float JScale = 100.0f;
    constexpr float CamNlYReference = 100.0f;
    constexpr float CamNlOffset = 0.2713f * CamNlYReference;
    constexpr float CamNlScale = 4.0f * CamNlYReference;

    constexpr float ChromaCompress = 2.4f;
    constexpr float ChromaCompressFact = 3.3f;
    constexpr float ChromaExpand = 1.3f;
    constexpr float ChromaExpandFact = 0.69f;
    constexpr float ChromaExpandThreshold = 0.5f;

    constexpr float SmoothCusps = 0.12f;
    constexpr float SmoothM = 0.27f;
    constexpr float CuspMidBlend = 1.3f;
    constexpr float FocusGainBlend = 0.3f;
    constexpr float FocusDistance = 1.35f;
    constexpr float FocusDistanceScaling = 1.75f;
    constexpr float CompressionThreshold = 0.75f;

    constexpr float GammaMinimum = 0.0f;
    constexpr float GammaMaximum = 5.0f;
    constexpr float GammaSearchStep = 0.4f;
    constexpr float GammaAccuracy = 1e-5f;

    constexpr unsigned CornerCount = 6;
    constexpr unsigned CycleCount = CornerCount + 2;
    constexpr unsigned MaxSortedHues = 2 * CornerCount;
    constexpr float ReachCuspTolerance = 1e-3f;
    constexpr float DisplayCuspTolerance = 1e-7f;

    constexpr PrimariesD Ap0{ { 0.7347, 0.2653 }, { 0.0000, 1.0000 },
        { 0.0001, -0.0770 }, { 0.32168, 0.33767 } };
    constexpr PrimariesD Ap1{ { 0.713, 0.293 }, { 0.165, 0.830 },
        { 0.128, 0.044 }, { 0.32168, 0.33767 } };
    // The model's own "CAM16" cone primaries (ACES 2 modified, not CIE CAM16 LMS).
    constexpr PrimariesD CamPrimaries{ { 0.8336, 0.1735 }, { 2.3854, -1.4659 },
        { 0.087, -0.125 }, { 0.333, 0.333 } };
    constexpr PrimariesD XyzE{ { 1.0, 0.0 }, { 0.0, 1.0 }, { 0.0, 0.0 },
        { 1.0 / 3.0, 1.0 / 3.0 } };

    // --- small linear algebra ---------------------------------------------------

    [[nodiscard]] inline F3 mul(const M3f& m, const F3& v) noexcept {
        return { v[0] * m[0] + v[1] * m[1] + v[2] * m[2],
                 v[0] * m[3] + v[1] * m[4] + v[2] * m[5],
                 v[0] * m[6] + v[1] * m[7] + v[2] * m[8] };
    }

    [[nodiscard]] M3f mul(const M3f& a, const M3f& b) noexcept {
        M3f r{};
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                r[row * 3 + col] = a[row * 3 + 0] * b[0 + col] +
                    a[row * 3 + 1] * b[3 + col] + a[row * 3 + 2] * b[6 + col];
            }
        }
        return r;
    }

    [[nodiscard]] M3d mul(const M3d& a, const M3d& b) noexcept {
        M3d r{};
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                r[row * 3 + col] = a[row * 3 + 0] * b[0 + col] +
                    a[row * 3 + 1] * b[3 + col] + a[row * 3 + 2] * b[6 + col];
            }
        }
        return r;
    }

    [[nodiscard]] M3d inverse(const M3d& m) noexcept {
        // Gauss-Jordan elimination with partial pivoting, in double.
        std::array<double, 18> a{};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) a[r * 6 + c] = m[r * 3 + c];
            a[r * 6 + 3 + r] = 1.0;
        }
        for (int col = 0; col < 3; ++col) {
            int pivot = col;
            for (int r = col + 1; r < 3; ++r) {
                if (std::abs(a[r * 6 + col]) > std::abs(a[pivot * 6 + col])) pivot = r;
            }
            if (pivot != col) {
                for (int c = 0; c < 6; ++c) std::swap(a[col * 6 + c], a[pivot * 6 + c]);
            }
            const double diagonal = a[col * 6 + col];
            for (int c = 0; c < 6; ++c) a[col * 6 + c] /= diagonal;
            for (int r = 0; r < 3; ++r) {
                if (r == col) continue;
                const double factor = a[r * 6 + col];
                for (int c = 0; c < 6; ++c) a[r * 6 + c] -= factor * a[col * 6 + c];
            }
        }
        M3d r{};
        for (int row = 0; row < 3; ++row) {
            for (int c = 0; c < 3; ++c) r[row * 3 + c] = a[row * 6 + 3 + c];
        }
        return r;
    }

    [[nodiscard]] M3f toFloat(const M3d& m) noexcept {
        M3f r{};
        for (size_t i = 0; i < 9; ++i) r[i] = static_cast<float>(m[i]);
        return r;
    }

    [[nodiscard]] M3f inverse(const M3f& m) noexcept {
        M3d d{};
        for (size_t i = 0; i < 9; ++i) d[i] = m[i];
        return toFloat(inverse(d));
    }

    [[nodiscard]] M3f diagonal(const F3& d) noexcept {
        return { d[0], 0.0f, 0.0f, 0.0f, d[1], 0.0f, 0.0f, 0.0f, d[2] };
    }

    [[nodiscard]] PrimariesD toDouble(const ColourPrimaries& p) noexcept {
        return { { p.red.x, p.red.y }, { p.green.x, p.green.y },
            { p.blue.x, p.blue.y }, { p.white.x, p.white.y } };
    }

    // RGB -> XYZ (Y of white = 1) from chromaticities, in double.
    [[nodiscard]] M3d rgbToXyz(const PrimariesD& p) noexcept {
        const M3d xyz{ p.r.x, p.g.x, p.b.x,
                       p.r.y, p.g.y, p.b.y,
                       1.0 - p.r.x - p.r.y, 1.0 - p.g.x - p.g.y, 1.0 - p.b.x - p.b.y };
        const M3d inv = inverse(xyz);
        const double white[3]{ p.w.x / p.w.y, 1.0, (1.0 - p.w.x - p.w.y) / p.w.y };
        M3d r{};
        for (int i = 0; i < 3; ++i) {
            const double gain = white[0] * inv[i * 3 + 0] + white[1] * inv[i * 3 + 1] +
                white[2] * inv[i * 3 + 2];
            for (int j = 0; j < 3; ++j) r[j * 3 + i] = gain * xyz[j * 3 + i];
        }
        return r;
    }

    // Primary conversion without white adaptation (both whites taken as given).
    [[nodiscard]] M3d rgbToRgb(const PrimariesD& source,
        const PrimariesD& destination) noexcept {
        return mul(inverse(rgbToXyz(destination)), rgbToXyz(source));
    }

    // The reference's RGBtoXYZ_f33 / XYZtoRGB_f33 (to illuminant-E XYZ, no CAT).
    [[nodiscard]] M3f rgbToXyzF(const PrimariesD& p) noexcept {
        return toFloat(rgbToRgb(p, XyzE));
    }
    [[nodiscard]] M3f xyzToRgbF(const PrimariesD& p) noexcept {
        return toFloat(inverse(rgbToRgb(p, XyzE)));
    }

    [[nodiscard]] inline float lerp(float a, float b, float t) noexcept {
        return (b - a) * t + a;
    }

    [[nodiscard]] inline F3 lerp(const F3& a, const F3& b, float t) noexcept {
        return { lerp(a[0], b[0], t), lerp(a[1], b[1], t), lerp(a[2], b[2], t) };
    }

    [[nodiscard]] inline F3 scale(float s, const F3& v) noexcept {
        return { s * v[0], s * v[1], s * v[2] };
    }

    // --- JMh appearance model (Hellwig 2022 as modified for ACES 2) ---------------

    struct JMhModel {
        M3f rgbToCone;     // RGB -> adapted, scaled cone response
        M3f coneToRgb;
        M3f coneToAab;     // compressed cone response -> A, a, b
        M3f aabToCone;
        float flNormalised = 0.0f;
        float cz = 0.0f;
        float czInverse = 0.0f;
        float aWhiteJ = 0.0f;
        float aWhiteJInverse = 0.0f;
    };

    [[nodiscard]] inline float compressCone(float rc) noexcept {
        const float flY = std::pow(rc, 0.42f);
        return flY / (CamNlOffset + flY);
    }

    [[nodiscard]] inline float decompressCone(float ra) noexcept {
        const float limited = std::min(ra, 0.99f);
        const float flY = (CamNlOffset * limited) / (1.0f - limited);
        return std::pow(flY, 1.0f / 0.42f);
    }

    [[nodiscard]] inline float compressConeSigned(float v) noexcept {
        return std::copysign(compressCone(std::abs(v)), v);
    }

    [[nodiscard]] inline float decompressConeSigned(float v) noexcept {
        return std::copysign(decompressCone(std::abs(v)), v);
    }

    [[nodiscard]] inline float achromaticToJ(float a, float cz) noexcept {
        return JScale * std::pow(a, cz);
    }

    [[nodiscard]] inline float jToAchromatic(float j, float czInverse) noexcept {
        return std::pow(j * (1.0f / JScale), czInverse);
    }

    [[nodiscard]] inline float achromaticToY(float a, const JMhModel& m) noexcept {
        return decompressCone(m.aWhiteJ * a) / m.flNormalised;
    }

    [[nodiscard]] inline float yToJUnsigned(float absY, const JMhModel& m) noexcept {
        const float ra = compressCone(absY * m.flNormalised);
        return achromaticToJ(ra * m.aWhiteJInverse, m.cz);
    }

    [[nodiscard]] inline float yToJ(float y, const JMhModel& m) noexcept {
        return std::copysign(yToJUnsigned(std::abs(y), m), y);
    }

    [[nodiscard]] float modelGamma() noexcept {
        return DimSurround[1] * (1.48f + std::sqrt(BackgroundLuminance / ReferenceLuminance));
    }

    [[nodiscard]] JMhModel makeModel(const PrimariesD& primaries) noexcept {
        const M3f baseConeToAab{ 2.0f, 1.0f, 1.0f / 20.0f,
                                 1.0f, -12.0f / 11.0f, 1.0f / 11.0f,
                                 1.0f / 9.0f, 1.0f / 9.0f, -2.0f / 9.0f };
        const M3f xyzToCam = xyzToRgbF(CamPrimaries);
        const M3f rgbToXyz = rgbToXyzF(primaries);
        const F3 whiteXyz = mul(rgbToXyz, F3{ ReferenceLuminance, ReferenceLuminance,
            ReferenceLuminance });
        const float whiteY = whiteXyz[1];
        const F3 whiteCam = mul(xyzToCam, whiteXyz);

        constexpr float k = 1.0f / (5.0f * AdaptingLuminance + 1.0f);
        constexpr float k4 = k * k * k * k;
        const float fl = 0.2f * k4 * (5.0f * AdaptingLuminance) +
            0.1f * std::pow(1.0f - k4, 2.0f) *
            std::pow(5.0f * AdaptingLuminance, 1.0f / 3.0f);
        const float flNormalised = fl / ReferenceLuminance;
        const float cz = modelGamma();

        const F3 degree{ flNormalised * whiteY / whiteCam[0],
                         flNormalised * whiteY / whiteCam[1],
                         flNormalised * whiteY / whiteCam[2] };
        const F3 whiteAdapted{ degree[0] * whiteCam[0], degree[1] * whiteCam[1],
                               degree[2] * whiteCam[2] };
        const F3 whiteResponse{ compressConeSigned(whiteAdapted[0]),
                                compressConeSigned(whiteAdapted[1]),
                                compressConeSigned(whiteAdapted[2]) };
        const M3f coneToAab = mul(diagonal(F3{ CamNlScale, CamNlScale, CamNlScale }),
            baseConeToAab);
        const float aWhite = coneToAab[0] * whiteResponse[0] +
            coneToAab[1] * whiteResponse[1] + coneToAab[2] * whiteResponse[2];

        JMhModel m{};
        const M3f rgbToCamScaled = mul(mul(xyzToCam, rgbToXyz),
            diagonal(F3{ ReferenceLuminance, ReferenceLuminance, ReferenceLuminance }));
        m.rgbToCone = mul(diagonal(degree), rgbToCamScaled);
        m.coneToRgb = inverse(m.rgbToCone);
        for (int c = 0; c < 3; ++c) m.coneToAab[c] = coneToAab[c] / aWhite;
        for (int c = 3; c < 9; ++c) m.coneToAab[c] = coneToAab[c] * 43.0f * DimSurround[2];
        m.aabToCone = inverse(m.coneToAab);
        m.flNormalised = flNormalised;
        m.cz = cz;
        m.czInverse = 1.0f / cz;
        m.aWhiteJ = compressCone(fl);
        m.aWhiteJInverse = 1.0f / m.aWhiteJ;
        return m;
    }

    [[nodiscard]] inline F3 rgbToAab(const F3& rgb, const JMhModel& m) noexcept {
        const F3 cone = mul(m.rgbToCone, rgb);
        const F3 response{ compressConeSigned(cone[0]), compressConeSigned(cone[1]),
                           compressConeSigned(cone[2]) };
        return mul(m.coneToAab, response);
    }

    [[nodiscard]] inline float wrapNegativeHue(float h) noexcept {
        return h < 0.0f ? h + HueLimit : h;
    }

    [[nodiscard]] inline F3 aabToJMh(const F3& aab, const JMhModel& m) noexcept {
        if (aab[0] <= 0.0f) return { 0.0f, 0.0f, 0.0f };
        const float j = achromaticToJ(aab[0], m.cz);
        const float colourfulness = std::sqrt(aab[1] * aab[1] + aab[2] * aab[2]);
        const float hueRadians = std::atan2(aab[2], aab[1]);
        return { j, colourfulness, wrapNegativeHue(180.0f * hueRadians / Pi) };
    }

    [[nodiscard]] inline F3 rgbToJMh(const F3& rgb, const JMhModel& m) noexcept {
        return aabToJMh(rgbToAab(rgb, m), m);
    }

    [[nodiscard]] inline F3 jmhToAab(const F3& jmh, float cosHue, float sinHue,
        const JMhModel& m) noexcept {
        return { jToAchromatic(jmh[0], m.czInverse), jmh[1] * cosHue, jmh[1] * sinHue };
    }

    [[nodiscard]] inline F3 aabToRgb(const F3& aab, const JMhModel& m) noexcept {
        const F3 response = mul(m.aabToCone, aab);
        const F3 cone{ decompressConeSigned(response[0]),
                       decompressConeSigned(response[1]),
                       decompressConeSigned(response[2]) };
        return mul(m.coneToRgb, cone);
    }

    [[nodiscard]] inline F3 jmhToRgb(const F3& jmh, const JMhModel& m) noexcept {
        const float hueRadians = Pi * jmh[2] / 180.0f;
        return aabToRgb(jmhToAab(jmh, std::cos(hueRadians), std::sin(hueRadians), m), m);
    }

    // --- tonescale (Lib.Academy.Tonescale.ctl) -----------------------------------

    struct ToneScale {
        float peak = 0.0f;       // n
        float normalisedWhite = 0.0f; // n_r
        float g = 0.0f;
        float t1 = 0.0f;
        float midGrey = 0.0f;    // c_t
        float s2 = 0.0f;
        float u2 = 0.0f;
        float m2 = 0.0f;
        float forwardLimit = 0.0f;
        float inverseLimit = 0.0f;
        float logPeak = 0.0f;
    };

    [[nodiscard]] ToneScale makeToneScale(float peak) noexcept {
        const float n = peak;
        const float nR = 100.0f;
        const float g = 1.15f;
        const float c = 0.18f;
        const float cD = 10.013f;
        const float wG = 0.14f;
        const float t1 = 0.04f;
        const float rHitMin = 128.0f;
        const float rHitMax = 896.0f;

        const float rHit = rHitMin + (rHitMax - rHitMin) *
            (std::log(n / nR) / std::log(10000.0f / 100.0f));
        const float m0 = n / nR;
        const float m1 = 0.5f * (m0 + std::sqrt(m0 * (m0 + 4.0f * t1)));
        const float u = std::pow((rHit / m1) / ((rHit / m1) + 1.0f), g);
        const float m = m1 / u;
        const float wI = std::log(n / 100.0f) / std::log(2.0f);
        const float cT = cD / nR * (1.0f + wI * wG);
        const float gIp = 0.5f * (cT + std::sqrt(cT * (cT + 4.0f * t1)));
        const float gIpp2 = -(m1 * std::pow((gIp / m), (1.0f / g))) /
            (std::pow(gIp / m, 1.0f / g) - 1.0f);
        const float w2 = c / gIpp2;
        const float s2 = w2 * m1 * ReferenceLuminance;
        const float u2 = std::pow((rHit / m1) / ((rHit / m1) + w2), g);
        const float m2 = m1 / u2;

        ToneScale t{};
        t.peak = n;
        t.normalisedWhite = nR;
        t.g = g;
        t.t1 = t1;
        t.midGrey = cT;
        t.s2 = s2;
        t.u2 = u2;
        t.m2 = m2;
        t.forwardLimit = 8.0f * rHit;
        t.inverseLimit = n / (u2 * nR);
        t.logPeak = std::log10(n / nR);
        return t;
    }

    [[nodiscard]] inline float toneScaleY(float y, const ToneScale& t) noexcept {
        const float f = t.m2 * std::pow(y / (y + t.s2), t.g);
        return std::max(0.0f, f * f / (f + t.t1)) * t.normalisedWhite;
    }

    // Tonescale applied to luminance, entered from the achromatic response.
    [[nodiscard]] inline float toneScaleAToJ(float a, const JMhModel& m,
        const ToneScale& t) noexcept {
        const float yIn = achromaticToY(a, m);
        const float yOut = toneScaleY(yIn, t);
        return std::copysign(yToJUnsigned(yOut, m), a);
    }

    // --- tables ------------------------------------------------------------------

    using Table1 = std::array<float, TotalSize>;
    using Table3 = std::array<F3, TotalSize>;

    [[nodiscard]] inline F3 unitCubeCorner(unsigned corner) noexcept {
        // Order R, Y, G, C, B, M so the hues rotate monotonically.
        return { ((corner + 1) % CornerCount) < 3 ? 1.0f : 0.0f,
                 ((corner + 5) % CornerCount) < 3 ? 1.0f : 0.0f,
                 ((corner + 3) % CornerCount) < 3 ? 1.0f : 0.0f };
    }

    [[nodiscard]] inline bool anyNegative(const F3& v) noexcept {
        return v[0] < 0.0f || v[1] < 0.0f || v[2] < 0.0f;
    }

    // Reach-gamut (AP1) colourfulness boundary at J = limitJMax, per integer hue.
    [[nodiscard]] Table1 makeReachTable(const JMhModel& reach, float limitJMax) noexcept {
        Table1 table{};
        for (unsigned i = 0; i < NominalSize; ++i) {
            const float hue = static_cast<float>(i);
            constexpr float searchRange = 50.0f;
            constexpr float searchMaximum = 1300.0f;
            float low = 0.0f;
            float high = low + searchRange;
            bool outside = false;
            while (!outside && high < searchMaximum) {
                outside = anyNegative(jmhToRgb(F3{ limitJMax, high, hue }, reach));
                if (!outside) {
                    low = high;
                    high = high + searchRange;
                }
            }
            while (high - low > 1e-2f) {
                const float sample = (high + low) / 2.0f;
                if (anyNegative(jmhToRgb(F3{ limitJMax, sample, hue }, reach))) {
                    high = sample;
                }
                else {
                    low = sample;
                }
            }
            table[i + FirstNominal] = high;
        }
        table[LowerWrap] = table[LastNominal];
        table[UpperWrap] = table[FirstNominal];
        return table;
    }

    [[nodiscard]] inline float reachFromTable(float hue, const Table1& table) noexcept {
        const auto base = static_cast<unsigned>(hue);
        const float t = hue - static_cast<float>(base);
        const unsigned lo = base + FirstNominal;
        return lerp(table[lo], table[lo + 1], t);
    }

    // Arrange six corners in a hue-ascending cycle with wrap copies at 0 and 7.
    template <typename Extra>
    void rotateIntoCycle(const std::array<F3, CornerCount>& jmh,
        std::array<F3, CycleCount>& cycle, Extra&& extra) noexcept {
        unsigned minimum = 0;
        for (unsigned i = 1; i < CornerCount; ++i) {
            if (jmh[i][2] < jmh[minimum][2]) minimum = i;
        }
        for (unsigned i = 0; i < CornerCount; ++i) {
            cycle[i + 1] = jmh[(i + minimum) % CornerCount];
            extra(i + 1, (i + minimum) % CornerCount);
        }
        cycle[0] = cycle[CornerCount];
        cycle[CornerCount + 1] = cycle[1];
        extra(0u, (CornerCount - 1 + minimum) % CornerCount);
        extra(CornerCount + 1, minimum);
        cycle[0][2] -= HueLimit;
        cycle[CornerCount + 1][2] += HueLimit;
    }

    [[nodiscard]] std::array<F3, CycleCount> reachCorners(const JMhModel& reach,
        float limitJ, float maximumSource) noexcept {
        const float limitA = jToAchromatic(limitJ, reach.czInverse);
        std::array<F3, CornerCount> corners{};
        for (unsigned i = 0; i < CornerCount; ++i) {
            const F3 direction = unitCubeCorner(i);
            float lower = 0.0f;
            float upper = maximumSource;
            while ((upper - lower) > ReachCuspTolerance) {
                const float test = (lower + upper) / 2.0f;
                const float a = rgbToAab(scale(test, direction), reach)[0];
                if (a < limitA) lower = test;
                else upper = test;
                if (a == limitA) break;
            }
            corners[i] = rgbToJMh(scale(upper, direction), reach);
        }
        std::array<F3, CycleCount> cycle{};
        rotateIntoCycle(corners, cycle, [](unsigned, unsigned) {});
        return cycle;
    }

    struct LimitingCorners {
        std::array<F3, CycleCount> rgb{};
        std::array<F3, CycleCount> jmh{};
    };

    [[nodiscard]] LimitingCorners limitingCorners(const JMhModel& limit,
        float peak) noexcept {
        std::array<F3, CornerCount> rgb{};
        std::array<F3, CornerCount> jmh{};
        for (unsigned i = 0; i < CornerCount; ++i) {
            rgb[i] = scale(peak / ReferenceLuminance, unitCubeCorner(i));
            jmh[i] = rgbToJMh(rgb[i], limit);
        }
        LimitingCorners result{};
        rotateIntoCycle(jmh, result.jmh, [&](unsigned to, unsigned from) {
            result.rgb[to] = rgb[from];
        });
        return result;
    }

    // Merge the two hue-sorted corner lists into unique sorted hues.
    unsigned mergeCornerHues(std::array<float, MaxSortedHues>& sorted,
        const std::array<F3, CycleCount>& reach,
        const std::array<F3, CycleCount>& display) noexcept {
        unsigned count = 0;
        unsigned r = 1;
        unsigned d = 1;
        while (r < CornerCount + 1 || d < CornerCount + 1) {
            const float reachHue = reach[r][2];
            const float displayHue = display[d][2];
            if (reachHue == displayHue) {
                sorted[count] = reachHue;
                ++r;
                ++d;
            }
            else if (reachHue < displayHue) {
                sorted[count] = reachHue;
                ++r;
            }
            else {
                sorted[count] = displayHue;
                ++d;
            }
            ++count;
        }
        return count;
    }

    void fillHueInterval(unsigned samples, float lower, float upper, Table1& table,
        unsigned base) noexcept {
        const float delta = (upper - lower) / static_cast<float>(samples);
        for (unsigned i = 0; i < samples; ++i) {
            table[base + i] = lower + static_cast<float>(i) * delta;
        }
    }

    // A near-uniform hue table that contains every corner hue exactly.
    [[nodiscard]] Table1 makeHueTable(const std::array<float, MaxSortedHues>& sorted,
        unsigned uniqueHues) noexcept {
        Table1 table{};
        const float idealSpacing = static_cast<float>(NominalSize) / HueLimit;
        std::array<unsigned, 2 * CornerCount + 2> positions{};
        unsigned last = std::numeric_limits<unsigned>::max();
        unsigned minimum = sorted[0] == 0.0f ? 0u : 1u;
        for (unsigned h = 0; h < uniqueHues; ++h) {
            unsigned nominal = std::min(std::max(static_cast<unsigned>(
                std::round(sorted[h] * idealSpacing)), minimum), NominalSize - 1);
            if (last == nominal) {
                // Two hues want the same index: move the previous one down if that
                // leaves its interval non-empty, else move this one up.
                if (h > 1 && positions[h - 2] != (positions[h - 1] - 1)) {
                    positions[h - 1] = positions[h - 1] - 1;
                }
                else {
                    nominal = nominal + 1;
                }
            }
            positions[h] = std::min(nominal, NominalSize - 1);
            last = minimum = nominal;
        }

        unsigned total = 0;
        unsigned i = 0;
        fillHueInterval(positions[i], 0.0f, sorted[i], table, total + 1);
        total += positions[i];
        for (++i; i < uniqueHues; ++i) {
            const unsigned samples = positions[i] - positions[i - 1];
            fillHueInterval(samples, sorted[i - 1], sorted[i], table, total + 1);
            total += samples;
        }
        fillHueInterval(NominalSize - total, sorted[i - 1], HueLimit, table, total + 1);
        table[LowerWrap] = table[LastNominal] - HueLimit;
        table[UpperWrap] = table[FirstNominal] + HueLimit;
        return table;
    }

    // Limiting-gamut cusp (J, M) at a hue, by bisection along the cube edge between
    // the two corners that bracket it. 'previous' resumes on the same edge.
    [[nodiscard]] F2 displayCusp(float hue, const LimitingCorners& corners,
        const JMhModel& limit, F2& previous) noexcept {
        unsigned upper = 1;
        for (unsigned i = upper; i < CycleCount; ++i) {
            if (corners.jmh[i][2] > hue) {
                upper = i;
                break;
            }
        }
        const unsigned lower = upper - 1;
        if (corners.jmh[lower][2] == hue) {
            return { corners.jmh[lower][0], corners.jmh[lower][1] };
        }
        const F3& rgbLower = corners.rgb[lower];
        const F3& rgbUpper = corners.rgb[upper];
        float lowerT = (static_cast<float>(upper) == previous[0]) ? previous[1] : 0.0f;
        float upperT = 1.0f;
        while ((upperT - lowerT) > DisplayCuspTolerance) {
            const float t = (lowerT + upperT) / 2.0f;
            const F3 jmh = rgbToJMh(lerp(rgbLower, rgbUpper, t), limit);
            if (jmh[2] < corners.jmh[lower][2]) upperT = t;
            else if (jmh[2] >= corners.jmh[upper][2]) lowerT = t;
            else if (jmh[2] > hue) upperT = t;
            else lowerT = t;
        }
        const float t = (lowerT + upperT) / 2.0f;
        const F3 jmh = rgbToJMh(lerp(rgbLower, rgbUpper, t), limit);
        previous = { static_cast<float>(upper), t };
        return { jmh[0], jmh[1] };
    }

    // --- gamut compression -------------------------------------------------------

    [[nodiscard]] inline float focusGain(float j, float threshold, float limitJMax,
        float focusDistance) noexcept {
        float gain = limitJMax * focusDistance;
        if (j > threshold) {
            float adjustment = std::log10((limitJMax - threshold) /
                std::max(0.0001f, limitJMax - j));
            adjustment = adjustment * adjustment + 1.0f;
            gain = gain * adjustment;
        }
        return gain;
    }

    [[nodiscard]] inline float solveJIntersect(float j, float m, float focusJ,
        float maxJ, float slopeGain) noexcept {
        const float mScaled = m / slopeGain;
        const float a = mScaled / focusJ;
        if (j < focusJ) {
            const float b = 1.0f - mScaled;
            const float c = -j;
            const float root = std::sqrt(b * b - 4.0f * a * c);
            return -2.0f * c / (b + root);
        }
        const float b = -(1.0f + mScaled + maxJ * a);
        const float c = maxJ * mScaled + j;
        const float root = std::sqrt(b * b - 4.0f * a * c);
        return -2.0f * c / (b - root);
    }

    [[nodiscard]] inline float smoothMinScaled(float a, float b, float reference) noexcept {
        const float s = SmoothCusps * reference;
        const float h = std::max(s - std::abs(a - b), 0.0f) / s;
        return std::min(a, b) - h * h * h * s * (1.0f / 6.0f);
    }

    [[nodiscard]] inline float compressionSlope(float intersectJ, float focusJ,
        float limitJMax, float slopeGain) noexcept {
        const float direction = (intersectJ < focusJ) ? intersectJ : (limitJMax - intersectJ);
        return direction * (intersectJ - focusJ) / (focusJ * slopeGain);
    }

    // M where the line J = slope * M + axisIntersect meets the hull
    // J = jMax * (M / mMax)^(1 / inverseGamma), by the reference's approximation.
    [[nodiscard]] inline float lineHullIntersectionM(float axisIntersect, float slope,
        float inverseGamma, float jMax, float mMax, float reference) noexcept {
        const float normalised = axisIntersect / reference;
        const float shifted = reference * std::pow(normalised, inverseGamma);
        return shifted * mMax / (jMax - slope * mMax);
    }

    [[nodiscard]] inline float gamutBoundaryM(const F2& cusp, float jMax,
        float topInverseGamma, float bottomInverseGamma, float sourceIntersect,
        float slope, float cuspIntersect) noexcept {
        const float lowerM = lineHullIntersectionM(sourceIntersect, slope,
            bottomInverseGamma, cusp[0], cusp[1], cuspIntersect);
        // The upper hull is mirrored about J = jMax.
        const float upperM = lineHullIntersectionM(jMax - sourceIntersect, -slope,
            topInverseGamma, jMax - cusp[0], cusp[1], jMax - cuspIntersect);
        return smoothMinScaled(lowerM, upperM, cusp[1]);
    }

    [[nodiscard]] inline float remapM(float m, float gamutM, float reachM,
        bool academyExact) noexcept {
        const float ratio = gamutM / reachM;
        const float proportion = std::max(ratio, CompressionThreshold);
        const float threshold = proportion * gamutM;
        // The reference returns m uncompressed when the gamut boundary lies beyond
        // the reach boundary; the default clamps to the gamut boundary (continuous
        // with the neighbouring compressed hues). See Aces2DisplayParameters.
        if (proportion >= 1.0f) return academyExact ? m : std::min(m, gamutM);
        if (m <= threshold) return m;
        const float mOffset = m - threshold;
        const float gamutOffset = gamutM - threshold;
        const float reachOffset = reachM - threshold;
        const float s = reachOffset / ((reachOffset / gamutOffset) - 1.0f);
        const float nd = mOffset / s;
        return threshold + s * nd / (1.0f + nd);
    }

    [[nodiscard]] inline float focusJ(float cuspJ, float midJ, float limitJMax) noexcept {
        return lerp(cuspJ, midJ, std::min(1.0f, CuspMidBlend - (cuspJ / limitJMax)));
    }

    struct GammaTest {
        F3 jmh;
        float sourceIntersect;
        float slope;
        float cuspIntersect;
    };

    [[nodiscard]] bool upperHullFits(const F2& cusp, const std::array<GammaTest, 5>& tests,
        float topInverseGamma, float peak, float limitJMax, float bottomInverseGamma,
        const JMhModel& limit) noexcept {
        const float luminanceLimit = peak / ReferenceLuminance;
        for (const GammaTest& test : tests) {
            const float m = gamutBoundaryM(cusp, limitJMax, topInverseGamma,
                bottomInverseGamma, test.sourceIntersect, test.slope, test.cuspIntersect);
            const float j = test.sourceIntersect + test.slope * m;
            const F3 rgb = jmhToRgb(F3{ j, m, test.jmh[2] }, limit);
            if (!(rgb[0] > luminanceLimit || rgb[1] > luminanceLimit ||
                  rgb[2] > luminanceLimit)) {
                return false;
            }
        }
        return true;
    }

} // namespace

struct Aces2OutputTransform::State {
    Aces2DisplayParameters parameters{};
    JMhModel input{};   // AP0
    JMhModel limit{};   // limiting primaries
    ToneScale tone{};
    float limitJMax = 0.0f;
    float modelGammaInverse = 0.0f;
    Table1 reachM{};
    // Chroma compression.
    float saturation = 0.0f;
    float saturationThreshold = 0.0f;
    float compression = 0.0f;
    float chromaCompressScale = 0.0f;
    // Gamut compression.
    float midJ = 0.0f;
    float focusDistance = 0.0f;
    float lowerHullGammaInverse = 0.0f;
    std::array<int, 2> hueSearchRange{};
    Table1 hues{};
    Table3 cusps{}; // J, M (smoothed), upper-hull inverse gamma
    // Input and output colour conversions.
    M3f ap1ToAp0{};
    M3f limitingToEncoding{};
    float inputLimit = 0.0f;
    float outputLimit = 0.0f;
    // M9d D2: null for the identity.
    std::shared_ptr<const DisplayAdaptation> adaptation;
};

namespace {

    using State = Aces2OutputTransform::State;

    [[nodiscard]] unsigned hueInterval(float hue, const State& s) noexcept {
        unsigned i = FirstNominal + static_cast<unsigned>(hue);
        unsigned lo = static_cast<unsigned>(std::max(static_cast<int>(LowerWrap),
            static_cast<int>(i) + s.hueSearchRange[0]));
        unsigned hi = static_cast<unsigned>(std::min(static_cast<int>(UpperWrap),
            static_cast<int>(i) + s.hueSearchRange[1]));
        while (lo + 1 < hi) {
            if (hue > s.hues[i]) lo = i;
            else hi = i;
            i = (lo + hi) / 2;
        }
        return std::max(1u, hi);
    }

    [[nodiscard]] F3 chromaCompress(const F3& jmh, float jTone, float mNorm,
        float reachM, const State& s) noexcept {
        const float j = jmh[0];
        const float m = jmh[1];
        float compressed = m;
        if (m != 0.0f) {
            const float nJ = jTone / s.limitJMax;
            const float snJ = std::max(0.0f, 1.0f - nJ);
            const float limit = std::pow(nJ, s.modelGammaInverse) * reachM / mNorm;
            const auto toe = [](float x, float toeLimit, float k1In, float k2In) {
                if (x > toeLimit) return x;
                const float k2 = std::max(k2In, 0.001f);
                const float k1 = std::sqrt(k1In * k1In + k2 * k2);
                const float k3 = (toeLimit + k1) / (toeLimit + k2);
                const float minusB = k3 * x - k1;
                const float minusAc = k2 * k3 * x;
                return 0.5f * (minusB + std::sqrt(minusB * minusB + 4.0f * minusAc));
            };
            compressed = m * std::pow(jTone / j, s.modelGammaInverse);
            compressed = compressed / mNorm;
            compressed = limit - toe(limit - compressed, limit - 0.001f,
                snJ * s.saturation, std::sqrt(nJ * nJ + s.saturationThreshold));
            compressed = toe(compressed, limit, nJ * s.compression, snJ);
            compressed = compressed * mNorm;
        }
        return { jTone, compressed, jmh[2] };
    }

    [[nodiscard]] F3 gamutCompress(const F3& jmh, float reachM, const State& s) noexcept {
        const float j = jmh[0];
        const float m = jmh[1];
        const float h = jmh[2];
        if (j <= 0.0f) return { 0.0f, 0.0f, h };
        // M9c C3: at or above the peak the limiting gamut has zero colourfulness.
        // The reference (and OCIO 2.4.2) only skips J > limitJMax; at J exactly
        // equal to it (the tone scale clipping to the peak) with a trace of M, the
        // compression solves 0/0 and the result is NaN, which encodes as black:
        // four exactly-black nodes in the pinned SDR LUT (L-colour finding). M = 0
        // at the peak is the limit both sides approach (white), so >= is used.
        if (m <= 0.0f || j >= s.limitJMax) return { j, 0.0f, h };

        const unsigned hi = hueInterval(h, s);
        const float t = (h - s.hues[hi - 1]) / (s.hues[hi] - s.hues[hi - 1]);
        const F3 cusp = lerp(s.cusps[hi - 1], s.cusps[hi], t);
        const F2 cuspJM{ cusp[0], cusp[1] };
        const float topInverseGamma = cusp[2];
        const float focus = focusJ(cuspJM[0], s.midJ, s.limitJMax);
        const float threshold = lerp(cuspJM[0], s.limitJMax, FocusGainBlend);

        const float slopeGain = focusGain(j, threshold, s.limitJMax, s.focusDistance);
        const float sourceIntersect = solveJIntersect(j, m, focus, s.limitJMax, slopeGain);
        const float slope = compressionSlope(sourceIntersect, focus, s.limitJMax, slopeGain);
        const float cuspIntersect = solveJIntersect(cuspJM[0], cuspJM[1], focus,
            s.limitJMax, slopeGain);
        const float boundaryM = gamutBoundaryM(cuspJM, s.limitJMax, topInverseGamma,
            s.lowerHullGammaInverse, sourceIntersect, slope, cuspIntersect);
        if (boundaryM <= 0.0f) return { j, 0.0f, h };
        const float reachBoundaryM = lineHullIntersectionM(sourceIntersect, slope,
            s.modelGammaInverse, s.limitJMax, reachM, s.limitJMax);
        const float remapped = remapM(m, boundaryM, reachBoundaryM,
            s.parameters.academyExactGamutEdge);
        return { sourceIntersect + remapped * slope, remapped, h };
    }

    [[nodiscard]] inline float chromaCompressNorm(float cosHue, float sinHue,
        float scaleFactor) noexcept {
        const float cos2 = 2.0f * cosHue * cosHue - 1.0f;
        const float sin2 = 2.0f * cosHue * sinHue;
        const float cos3 = 4.0f * cosHue * cosHue * cosHue - 3.0f * cosHue;
        const float sin3 = 3.0f * sinHue - 4.0f * sinHue * sinHue * sinHue;
        const float m = 11.34072f * cosHue + 16.46899f * cos2 + 7.88380f * cos3 +
            14.66441f * sinHue + -6.37224f * sin2 + 9.19364f * sin3 + 77.12896f;
        return m * scaleFactor;
    }

    [[nodiscard]] inline float sanitise(float v, float limit) noexcept {
        if (!(v > 0.0f)) return 0.0f; // also NaN
        return v < limit ? v : limit;
    }

    void buildState(State& s) {
        const Aces2DisplayParameters& p = s.parameters;
        const float peak = p.peakLuminanceNits;
        const PrimariesD limiting = toDouble(p.limitingPrimaries);
        const PrimariesD encoding = toDouble(p.encodingPrimaries);

        s.input = makeModel(Ap0);
        s.limit = makeModel(limiting);
        const JMhModel reach = makeModel(Ap1);
        s.tone = makeToneScale(peak);

        s.limitJMax = yToJ(peak, s.input);
        s.modelGammaInverse = 1.0f / modelGamma();
        s.reachM = makeReachTable(reach, s.limitJMax);

        s.compression = ChromaCompress + (ChromaCompress * ChromaCompressFact) * s.tone.logPeak;
        s.saturation = std::max(0.2f,
            ChromaExpand - (ChromaExpand * ChromaExpandFact) * s.tone.logPeak);
        s.saturationThreshold = ChromaExpandThreshold / s.tone.peak;
        s.chromaCompressScale = std::pow(0.03379f * peak, 0.30596f) - 0.45135f;

        s.midJ = yToJ(s.tone.midGrey * ReferenceLuminance, s.input);
        s.focusDistance = FocusDistance + FocusDistance * FocusDistanceScaling * s.tone.logPeak;
        s.lowerHullGammaInverse = 1.0f / (1.14f + 0.07f * s.tone.logPeak);

        // Hue table through the reach and limiting-gamut corners, then the cusps.
        const std::array<F3, CycleCount> reachCycle =
            reachCorners(reach, s.limitJMax, s.tone.forwardLimit);
        const LimitingCorners limitCycle = limitingCorners(s.limit, peak);
        std::array<float, MaxSortedHues> sorted{};
        const unsigned unique = mergeCornerHues(sorted, reachCycle, limitCycle.jmh);
        s.hues = makeHueTable(sorted, unique);

        F2 previous{ 0.0f, 0.0f };
        for (unsigned i = FirstNominal; i != UpperWrap; ++i) {
            const F2 jm = displayCusp(s.hues[i], limitCycle, s.limit, previous);
            s.cusps[i] = { jm[0], jm[1] * (1.0f + SmoothM * SmoothCusps), s.hues[i] };
        }
        s.cusps[LowerWrap] = { s.cusps[LastNominal][0], s.cusps[LastNominal][1],
            s.hues[LowerWrap] };
        s.cusps[UpperWrap] = { s.cusps[FirstNominal][0], s.cusps[FirstNominal][1],
            s.hues[UpperWrap] };

        // Hue-linearity search range (before column 2 becomes the gamma).
        s.hueSearchRange = { 0, 1 };
        for (unsigned i = FirstNominal; i != UpperWrap; ++i) {
            const unsigned position = FirstNominal + static_cast<unsigned>(s.cusps[i][2]);
            const int delta = static_cast<int>(i) - static_cast<int>(position);
            s.hueSearchRange[0] = std::min(s.hueSearchRange[0], delta);
            s.hueSearchRange[1] = std::max(s.hueSearchRange[1], delta + 1);
        }

        // Upper-hull gamma per hue.
        constexpr std::array<float, 5> testPositions{ 0.01f, 0.1f, 0.5f, 0.8f, 0.99f };
        for (unsigned i = FirstNominal; i != UpperWrap; ++i) {
            const float hue = s.hues[i];
            const F2 cusp{ s.cusps[i][0], s.cusps[i][1] };
            const float threshold = lerp(cusp[0], s.limitJMax, FocusGainBlend);
            const float focus = focusJ(cusp[0], s.midJ, s.limitJMax);
            std::array<GammaTest, 5> tests{};
            for (size_t k = 0; k < tests.size(); ++k) {
                const float testJ = lerp(cusp[0], s.limitJMax, testPositions[k]);
                const float slopeGain = focusGain(testJ, threshold, s.limitJMax,
                    s.focusDistance);
                const float sourceIntersect = solveJIntersect(testJ, cusp[1], focus,
                    s.limitJMax, slopeGain);
                tests[k] = { F3{ testJ, cusp[1], hue }, sourceIntersect,
                    compressionSlope(sourceIntersect, focus, s.limitJMax, slopeGain),
                    solveJIntersect(cusp[0], cusp[1], focus, s.limitJMax, slopeGain) };
            }
            const auto fits = [&](float gamma) {
                return upperHullFits(cusp, tests, 1.0f / gamma, peak, s.limitJMax,
                    s.lowerHullGammaInverse, s.limit);
            };
            float low = GammaMinimum;
            float high = low + GammaSearchStep;
            bool outside = false;
            while (!outside && high < GammaMaximum) {
                if (!fits(high)) {
                    low = high;
                    high = high + GammaSearchStep;
                }
                else {
                    outside = true;
                }
            }
            while ((high - low) > GammaAccuracy) {
                const float test = (high + low) / 2.0f;
                if (fits(test)) high = test;
                else low = test;
            }
            s.cusps[i][2] = 1.0f / high;
        }
        s.cusps[LowerWrap][2] = s.cusps[LastNominal][2];
        s.cusps[UpperWrap][2] = s.cusps[FirstNominal][2];

        // Input: ACEScg -> ACES2065-1 (no adaptation, shared D60 white), clamped in
        // AP1 first. Output: limiting RGB -> encoding RGB via XYZ, no adaptation.
        s.ap1ToAp0 = toFloat(rgbToRgb(Ap1, Ap0));
        s.inputLimit = 8.0f * (128.0f + 768.0f *
            (std::log(peak / 100.0f) / std::log(10000.0f / 100.0f)));
        s.outputLimit = peak / 100.0f;

        M3d limitingToEncoding = mul(inverse(rgbToXyz(encoding)), rgbToXyz(limiting));
        double outputScale = 1.0;
        if (p.scaleWhite) {
            const M3d direct = rgbToRgb(limiting, encoding);
            const double white = std::max({ direct[0] + direct[1] + direct[2],
                direct[3] + direct[4] + direct[5], direct[6] + direct[7] + direct[8] });
            outputScale = 1.0 / white;
        }
        outputScale *= static_cast<double>(p.linearScale);
        for (double& v : limitingToEncoding) v *= outputScale;
        s.limitingToEncoding = toFloat(limitingToEncoding);

        // M9d D2: the adaptation pivots on the luminance of scene 1.0 after the
        // tonescale (ACES 2 has no reference-white parameter).
        if (!p.adaptation.isIdentity()) {
            const F3 sceneWhite = mul(s.ap1ToAp0, F3{ 1.0f, 1.0f, 1.0f });
            const float whiteJ = toneScaleAToJ(rgbToAab(sceneWhite, s.input)[0], s.input,
                s.tone);
            const float whiteNits = achromaticToY(
                jToAchromatic(whiteJ, s.input.czInverse), s.input);
            s.adaptation = makeDisplayAdaptation(p.adaptation, peak, whiteNits);
        }
    }

    [[nodiscard]] Aces2DisplayParameters normalised(Aces2DisplayParameters p) noexcept {
        if (!std::isfinite(p.peakLuminanceNits)) p.peakLuminanceNits = 100.0f;
        p.peakLuminanceNits = std::clamp(p.peakLuminanceNits, 1.0f, 10000.0f);
        if (!std::isfinite(p.linearScale) || p.linearScale <= 0.0f) p.linearScale = 1.0f;
        return p;
    }

} // namespace

Aces2OutputTransform::Aces2OutputTransform(const Aces2DisplayParameters& parameters) {
    auto state = std::make_shared<State>();
    state->parameters = normalised(parameters);
    buildState(*state);
    m_state = std::move(state);
}

glm::vec3 Aces2OutputTransform::evaluate(glm::vec3 acesCg) const noexcept {
    const State& s = *m_state;
    const F3 ap1{ sanitise(acesCg.x, s.inputLimit), sanitise(acesCg.y, s.inputLimit),
                  sanitise(acesCg.z, s.inputLimit) };
    const F3 ap0 = mul(s.ap1ToAp0, ap1);

    const F3 aab = rgbToAab(ap0, s.input);
    F3 jmh = aabToJMh(aab, s.input);
    if (jmh[2] >= HueLimit) jmh[2] -= HueLimit;

    const float reachM = reachFromTable(jmh[2], s.reachM);
    const float hueRadians = Pi * jmh[2] / 180.0f;
    const float cosHue = std::cos(hueRadians);
    const float sinHue = std::sin(hueRadians);
    const float mNorm = chromaCompressNorm(cosHue, sinHue, s.chromaCompressScale);

    float jTone = toneScaleAToJ(aab[0], s.input, s.tone);
    if (s.adaptation) jTone = s.adaptation->lightness(jTone);
    F3 toned = chromaCompress(jmh, jTone, mNorm, reachM, s);
    if (s.adaptation) toned[1] *= s.adaptation->colourfulnessScale();
    const F3 compressed = gamutCompress(toned, reachM, s);

    const F3 limiting = aabToRgb(jmhToAab(compressed, cosHue, sinHue, s.limit), s.limit);
    const F3 clamped{ sanitise(limiting[0], s.outputLimit),
                      sanitise(limiting[1], s.outputLimit),
                      sanitise(limiting[2], s.outputLimit) };
    const F3 encoded = mul(s.limitingToEncoding, clamped);
    return { encoded[0], encoded[1], encoded[2] };
}

glm::vec3 Aces2OutputTransform::evaluateEncoded(glm::vec3 acesCg,
    Aces2Encoding encoding) const noexcept {
    return encodeAces2Display(evaluate(acesCg), encoding);
}

const Aces2DisplayParameters& Aces2OutputTransform::parameters() const noexcept {
    return m_state->parameters;
}

Aces2TransformSummary Aces2OutputTransform::summary() const noexcept {
    const State& s = *m_state;
    Aces2TransformSummary summary{};
    summary.peakLuminanceNits = s.parameters.peakLuminanceNits;
    summary.forwardLimit = s.inputLimit;
    summary.limitJMax = s.limitJMax;
    summary.midJ = s.midJ;
    summary.focusDistance = s.focusDistance;
    summary.lowerHullGammaInverse = s.lowerHullGammaInverse;
    summary.hueSearchRange = s.hueSearchRange;
    return summary;
}

glm::vec3 aces2InputJMh(glm::vec3 acesCg) noexcept {
    // The same model and matrix buildState() makes for the input side.
    static const JMhModel model = makeModel(Ap0);
    static const M3f ap1ToAp0 = toFloat(rgbToRgb(Ap1, Ap0));
    F3 jmh = rgbToJMh(mul(ap1ToAp0, F3{ acesCg.x, acesCg.y, acesCg.z }), model);
    if (jmh[2] >= HueLimit) jmh[2] -= HueLimit;
    return { jmh[0], jmh[1], jmh[2] };
}

glm::vec3 aces2RgbToJMh(glm::vec3 rgb, const ColourPrimaries& primaries) noexcept {
    const JMhModel model = makeModel(toDouble(primaries));
    F3 jmh = rgbToJMh(F3{ rgb.x, rgb.y, rgb.z }, model);
    if (jmh[2] >= HueLimit) jmh[2] -= HueLimit;
    return { jmh[0], jmh[1], jmh[2] };
}

struct Aces2JMhModel::Model {
    JMhModel jmh;
};

Aces2JMhModel::Aces2JMhModel(const ColourPrimaries& primaries)
    : m_model(std::make_shared<Model>(Model{ makeModel(toDouble(primaries)) })) {}

glm::vec3 Aces2JMhModel::toJMh(glm::vec3 rgb) const noexcept {
    F3 jmh = rgbToJMh(F3{ rgb.x, rgb.y, rgb.z }, m_model->jmh);
    if (jmh[2] >= HueLimit) jmh[2] -= HueLimit;
    return { jmh[0], jmh[1], jmh[2] };
}

glm::vec3 Aces2JMhModel::fromJMh(glm::vec3 jmh) const noexcept {
    const F3 rgb = jmhToRgb(F3{ jmh.x, jmh.y, jmh.z }, m_model->jmh);
    return { rgb[0], rgb[1], rgb[2] };
}

float Aces2JMhModel::luminanceToJ(float nits) const noexcept {
    return yToJ(nits, m_model->jmh);
}

float Aces2JMhModel::jToLuminance(float j) const noexcept {
    const float a = jToAchromatic(std::abs(j), m_model->jmh.czInverse);
    return std::copysign(achromaticToY(a, m_model->jmh), j);
}

glm::mat3 aces2RgbToRgb(const ColourPrimaries& from, const ColourPrimaries& to) noexcept {
    const M3f m = toFloat(rgbToRgb(toDouble(from), toDouble(to)));
    // glm is column-major: element (row r, column c) is m[c][r].
    glm::mat3 result{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) result[c][r] = m[r * 3 + c];
    return result;
}

ColourPrimaries aces2Ap1Primaries() noexcept {
    return { { static_cast<float>(Ap1.r.x), static_cast<float>(Ap1.r.y) },
        { static_cast<float>(Ap1.g.x), static_cast<float>(Ap1.g.y) },
        { static_cast<float>(Ap1.b.x), static_cast<float>(Ap1.b.y) },
        { static_cast<float>(Ap1.w.x), static_cast<float>(Ap1.w.y) } };
}

float encodeAces2Srgb(float displayLinear) noexcept {
    // OCIO's MONCURVE_REV(gamma 2.4, offset 0.055): the sRGB piecewise curve with
    // the linear segment derived for C1 continuity (slope ~12.923, break ~0.00304),
    // which differs slightly from IEC 61966-2-1's rounded 12.92 / 0.0031308.
    // breakPoint = (offset * gamma / ((gamma - 1) * (1 + offset)))^gamma and
    // slope = ((gamma - 1) / offset)^(gamma - 1) * ((1 + offset) / gamma)^gamma,
    // evaluated in double and rounded to float (0.0030399346..., 12.9232101...).
    constexpr double gamma = 2.4;
    constexpr double offset = 0.055;
    constexpr float breakPoint = static_cast<float>(0.0030399346397784323);
    constexpr float slope = static_cast<float>(12.923210180787857);
    if (!(displayLinear > 0.0f)) return 0.0f;
    if (displayLinear <= breakPoint) return displayLinear * slope;
    const float v = std::isinf(displayLinear) ? 1.0f : displayLinear;
    return std::pow(v, static_cast<float>(1.0 / gamma)) * static_cast<float>(1.0 + offset) -
        static_cast<float>(offset);
}

float encodeAces2Pq(float displayLinear) noexcept {
    if (std::isnan(displayLinear)) return 0.0f;
    const double nits = std::abs(static_cast<double>(displayLinear)) * 100.0;
    return std::copysign(static_cast<float>(encodeSt2084FromNits(nits)), displayLinear);
}

glm::vec3 encodeAces2Display(glm::vec3 displayLinear, Aces2Encoding encoding) noexcept {
    if (encoding == Aces2Encoding::St2084Pq) {
        return { encodeAces2Pq(displayLinear.x), encodeAces2Pq(displayLinear.y),
                 encodeAces2Pq(displayLinear.z) };
    }
    return { encodeAces2Srgb(displayLinear.x), encodeAces2Srgb(displayLinear.y),
             encodeAces2Srgb(displayLinear.z) };
}

} // namespace Iridium::Color
