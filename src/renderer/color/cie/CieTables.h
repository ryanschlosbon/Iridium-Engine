#pragma once

// CIE observer tables (M9d D1, ADR-0018 Amendment 2).
//
// Declarations only. The data is in the generated sources next to this header
// (tools/color/GenerateCieTables.py), which are CIE datasets under CC BY-SA 4.0; see
// README.md in this directory. Use renderer/color/Spectral.h instead of these arrays.
//
// Each table has one row per nanometre, starting at its FirstNm. An observer row
// holds the x-bar, y-bar and z-bar values at that wavelength; an illuminant row holds
// the relative spectral power.

#include <cstddef>

namespace Iridium::Color::Cie {

    // CIE 1931 colour-matching functions, 2 degree observer: 360 nm to 830 nm.
    inline constexpr int kXyz1931TwoDegreeFirstNm = 360;
    inline constexpr std::size_t kXyz1931TwoDegreeCount = 471;
    extern const double kXyz1931TwoDegree[kXyz1931TwoDegreeCount][3];

    // CIE 2015 cone-fundamental-based spectral tristimulus values, 2 degree field
    // (CIE 170-2:2015): 390 nm to 830 nm.
    inline constexpr int kCfb2015TwoDegreeFirstNm = 390;
    inline constexpr std::size_t kCfb2015TwoDegreeCount = 441;
    extern const double kCfb2015TwoDegree[kCfb2015TwoDegreeCount][3];

    // CIE standard illuminant D65, relative spectral power (100 at 560 nm): 300 nm to
    // 830 nm.
    inline constexpr int kStandardIlluminantD65FirstNm = 300;
    inline constexpr std::size_t kStandardIlluminantD65Count = 531;
    extern const double kStandardIlluminantD65[kStandardIlluminantD65Count];

} // namespace Iridium::Color::Cie
