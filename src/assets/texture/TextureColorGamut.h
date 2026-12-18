#pragma once

// M9d D3: converting a colour texture from the gamut its source is tagged with to
// the gamut it is stored in (TextureGamutSettings).

#include "assets/texture/TextureMipGenerator.h"
#include "assets/texture/TextureProduct.h"

#include <array>

namespace Iridium {

    // Linear source RGB to linear storage RGB, row-major, with Bradford adaptation
    // between the two whites. The identity when source and storage agree. Rec.709
    // to ACEScg is the engine's frozen matrix (renderer/color/SceneColor), so a
    // Rec.709 texture stored as ACEScg renders as it does through the shader's
    // matrix.
    [[nodiscard]] std::array<double, 9> textureGamutMatrix(
        const TextureGamutSettings& settings) noexcept;

    // Converts an image's colour in place: decode the source's curve (the sRGB
    // curve, or its pure gamma) when the view is sRGB-encoded, apply the matrix in
    // linear light, clamp to [0, 1] and encode with the sRGB curve again. Alpha is
    // untouched. Does nothing for the default settings.
    void convertTextureGamut(FloatRgbaImage& image, const TextureGamutSettings& settings,
        bool srgbEncoded);

} // namespace Iridium
