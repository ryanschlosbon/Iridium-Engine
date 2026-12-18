#pragma once

// M9d D3: the colour information embedded in an image file.
//
// Reads what the file says about its own colour space, without decoding the image:
//   - PNG: the cICP chunk (coding-independent code points), the iCCP chunk (an ICC
//     profile) and the sRGB chunk, in that order of precedence (PNG, third edition).
//   - JPEG: an ICC profile in APP2 segments.
// An ICC profile is read only as far as a matrix RGB profile goes: its three
// colorants (which give the gamut exactly), its tone curve when that is the sRGB
// curve, linear or a pure gamma, and its description. No ICC library is used.
//
// Whether the result is used is the importer's decision. glTF says colour
// information embedded in an image must be ignored, so the glTF importer uses it
// only for images the user sets to "from file".

#include "assets/texture/TextureProduct.h"

#include <cstddef>
#include <span>
#include <string>

namespace Iridium {

    struct TextureSourceColorInfo {
        enum class Origin : uint8_t {
            None,         // the file says nothing
            PngCicp,
            PngSrgb,
            IccProfile,
        };
        Origin origin = Origin::None;
        // True when `gamut` is something the cook can convert from.
        bool usable = false;
        // The source gamut (and transfer) the file declares; `storage` is left at
        // its default for the importer to choose.
        TextureGamutSettings gamut;
        // For people: "Display P3 (ICC profile \"Display P3\")".
        std::string description;
        // Why the information is not usable, or what was approximated.
        std::string note;
    };

    [[nodiscard]] TextureSourceColorInfo probeTextureSourceColor(
        std::span<const std::byte> fileBytes);

    // The same from a bare ICC profile (exposed for tests).
    [[nodiscard]] TextureSourceColorInfo readIccColorInfo(std::span<const std::byte> profile);

} // namespace Iridium
