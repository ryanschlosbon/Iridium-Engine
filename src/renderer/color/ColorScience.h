#pragma once

// Colour-science reference math (M9c C2, ADR-0018 decisions 4 and 5).
//
// Pure, deterministic, double-precision functions with no allocation. They serve the
// colour-evaluation tool, colour tests and settings-time bakes; nothing here runs per
// pixel in the renderer. The sRGB and ST 2084 (PQ) transfer functions and the frozen
// sRGB<->ACEScg matrices stay in SceneColor.h and are reused from there.
//
// Conventions:
//   - XYZ is CIE 1931 2-degree, relative (Y = 1 for the adopted white) unless a
//     function says it takes absolute luminance (cd/m^2, "nits").
//   - Matrices act on column vectors: out = M * in.
//   - Angles are in degrees, in [0, 360).

#include "renderer/color/SceneColor.h"

#include <array>
#include <cstdint>

namespace Iridium::Color {

    using Vec3 = std::array<double, 3>;

    struct Mat3 {
        std::array<Vec3, 3> rows{};
    };

    [[nodiscard]] Vec3 multiply(const Mat3& matrix, const Vec3& value) noexcept;
    [[nodiscard]] Mat3 multiply(const Mat3& left, const Mat3& right) noexcept;
    // Returns the identity for a singular matrix (never reached for valid primaries).
    [[nodiscard]] Mat3 inverse(const Mat3& matrix) noexcept;
    [[nodiscard]] Mat3 identityMatrix() noexcept;
    [[nodiscard]] inline Vec3 toVec3(Rgb value) noexcept { return { value.r, value.g, value.b }; }
    [[nodiscard]] inline Rgb toRgb(const Vec3& value) noexcept {
        return { value[0], value[1], value[2] };
    }

    // ------------------------------------------------------------ chromaticities

    struct Xy {
        double x = 0.0;
        double y = 0.0;
    };

    struct ColorPrimaries {
        Xy red;
        Xy green;
        Xy blue;
        Xy white;
    };

    namespace Whites {
        // CIE D65 and D50 as used by sRGB/BT.709/BT.2020 and ICC (4-decimal xy).
        inline constexpr Xy D65{ 0.3127, 0.3290 };
        inline constexpr Xy D50{ 0.3457, 0.3585 };
        // The ACES white (approximately D60), SMPTE ST 2065-1.
        inline constexpr Xy AcesD60{ 0.32168, 0.33767 };
    } // namespace Whites

    namespace Primaries {
        inline constexpr ColorPrimaries Ap0{ { 0.7347, 0.2653 }, { 0.0, 1.0 },
            { 0.0001, -0.0770 }, Whites::AcesD60 };
        inline constexpr ColorPrimaries Ap1{ { 0.713, 0.293 }, { 0.165, 0.830 },
            { 0.128, 0.044 }, Whites::AcesD60 };
        inline constexpr ColorPrimaries Rec709{ { 0.64, 0.33 }, { 0.30, 0.60 },
            { 0.15, 0.06 }, Whites::D65 };
        inline constexpr ColorPrimaries P3D65{ { 0.680, 0.320 }, { 0.265, 0.690 },
            { 0.150, 0.060 }, Whites::D65 };
        inline constexpr ColorPrimaries Rec2020{ { 0.708, 0.292 }, { 0.170, 0.797 },
            { 0.131, 0.046 }, Whites::D65 };
    } // namespace Primaries

    // XYZ of a chromaticity at luminance Y (Y = 1 by default). y == 0 yields zero.
    [[nodiscard]] Vec3 xyToXyz(Xy chromaticity, double luminance = 1.0) noexcept;
    [[nodiscard]] Vec3 xyYToXyz(const Vec3& xyY) noexcept;
    // For black (X + Y + Z == 0) the chromaticity of `blackChromaticity` is returned.
    [[nodiscard]] Vec3 xyzToXyY(const Vec3& xyz,
        Xy blackChromaticity = Whites::D65) noexcept;

    // Normalised primary matrix: linear RGB (white = 1,1,1) to XYZ (white Y = 1).
    [[nodiscard]] Mat3 rgbToXyzMatrix(const ColorPrimaries& primaries) noexcept;
    [[nodiscard]] Mat3 xyzToRgbMatrix(const ColorPrimaries& primaries) noexcept;

    // ------------------------------------------------------------ adaptation

    enum class AdaptationMethod : uint8_t {
        Bradford,
        Cat02,
        // No adaptation: XYZ passes through unchanged (white points must already agree).
        None,
    };

    // Von Kries adaptation in the method's cone space:
    // M^-1 * diag(dst / src) * M, with src/dst the white XYZ in that space.
    [[nodiscard]] Mat3 chromaticAdaptationMatrix(const Vec3& sourceWhiteXyz,
        const Vec3& destinationWhiteXyz, AdaptationMethod method) noexcept;
    [[nodiscard]] Mat3 chromaticAdaptationMatrix(Xy sourceWhite, Xy destinationWhite,
        AdaptationMethod method) noexcept;

    // Linear RGB in `source` to linear RGB in `destination`, adapting the white with
    // `method` when the two whites differ.
    [[nodiscard]] Mat3 rgbToRgbMatrix(const ColorPrimaries& source,
        const ColorPrimaries& destination,
        AdaptationMethod method = AdaptationMethod::Bradford) noexcept;

    // ------------------------------------------------------------ CIELAB / CIEDE2000

    // CIE 1976 L*a*b* relative to `whiteXyz` (same scale as `xyz`).
    [[nodiscard]] Vec3 xyzToLab(const Vec3& xyz, const Vec3& whiteXyz) noexcept;
    [[nodiscard]] Vec3 labToXyz(const Vec3& lab, const Vec3& whiteXyz) noexcept;
    // (L, C, h) from (L, a, b); h in degrees [0, 360). Shared by CIELAB and OKLab.
    [[nodiscard]] Vec3 labToLch(const Vec3& lab) noexcept;
    [[nodiscard]] Vec3 lchToLab(const Vec3& lch) noexcept;
    // CIEDE2000 (CIE 142-2001), as specified by Sharma, Wu and Dalal (2005).
    [[nodiscard]] double deltaE2000(const Vec3& lab1, const Vec3& lab2,
        double kL = 1.0, double kC = 1.0, double kH = 1.0) noexcept;

    // ------------------------------------------------------------ ICtCp / Delta E ITP

    // ITU-R BT.2100 ICtCp (PQ) from linear Rec.2020 RGB in absolute cd/m^2.
    [[nodiscard]] Vec3 rec2020NitsToIctcp(const Vec3& rec2020Nits) noexcept;
    [[nodiscard]] Vec3 ictcpToRec2020Nits(const Vec3& ictcp) noexcept;
    // ITU-R BT.2124: 720 * sqrt(dI^2 + dT^2 + dP^2), T = 0.5 Ct, P = Cp.
    [[nodiscard]] double deltaEItp(const Vec3& ictcp1, const Vec3& ictcp2) noexcept;
    // Hue angle of (Ct, Cp) in degrees [0, 360), and chroma sqrt(Ct^2 + Cp^2).
    [[nodiscard]] double ictcpHueDegrees(const Vec3& ictcp) noexcept;
    [[nodiscard]] double ictcpChroma(const Vec3& ictcp) noexcept;

    // ------------------------------------------------------------ OKLab

    // Ottosson (2020) OKLab from XYZ relative to D65 (white Y = 1 gives L = 1).
    [[nodiscard]] Vec3 xyzD65ToOklab(const Vec3& xyz) noexcept;
    [[nodiscard]] Vec3 oklabToXyzD65(const Vec3& oklab) noexcept;
    [[nodiscard]] Vec3 linearSrgbToOklab(const Vec3& linearSrgb) noexcept;
    // OKLab's matrices (Ottosson): XYZ (D65) -> LMS, and cube-rooted LMS -> Lab.
    [[nodiscard]] Mat3 oklabXyzToLmsMatrix() noexcept;
    [[nodiscard]] Mat3 oklabLmsToLabMatrix() noexcept;
    [[nodiscard]] Vec3 oklabToLinearSrgb(const Vec3& oklab) noexcept;
    [[nodiscard]] inline Vec3 oklabToOklch(const Vec3& oklab) noexcept { return labToLch(oklab); }
    [[nodiscard]] inline Vec3 oklchToOklab(const Vec3& oklch) noexcept { return lchToLab(oklch); }

    // ------------------------------------------------------------ log encodings

    // ACEScct (Academy S-2016-001) and ACEScc (S-2014-003), per channel.
    [[nodiscard]] double encodeAcesCct(double linear) noexcept;
    [[nodiscard]] double decodeAcesCct(double encoded) noexcept;
    [[nodiscard]] double encodeAcesCc(double linear) noexcept;
    [[nodiscard]] double decodeAcesCc(double encoded) noexcept;

    // ITU-R BT.2100 HLG OETF (scene-linear [0, 1] -> signal [0, 1]) and its inverse.
    // The OOTF (system gamma) is not included.
    [[nodiscard]] double encodeHlgOetf(double sceneLinear) noexcept;
    [[nodiscard]] double decodeHlgOetf(double signal) noexcept;

    // Hue difference b - a in degrees, wrapped to (-180, 180].
    [[nodiscard]] double hueDifferenceDegrees(double a, double b) noexcept;

} // namespace Iridium::Color
