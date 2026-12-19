#include "assets/texture/TextureColorGamut.h"

#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>

namespace Iridium {

    namespace {

        using Color::Mat3;
        using Color::Vec3;

        const Vec3 D50WhiteXyz = Color::xyToXyz(Color::Whites::D50);

        struct GamutBasis {
            Mat3 rgbToXyz;
            Vec3 whiteXyz;
        };

        [[nodiscard]] GamutBasis named(const Color::ColorPrimaries& primaries) noexcept {
            return { Color::rgbToXyzMatrix(primaries), Color::xyToXyz(primaries.white) };
        }

        [[nodiscard]] GamutBasis basisOf(TextureColorGamut gamut,
            const std::array<float, 9>& customToXyzD50) noexcept {
            switch (gamut) {
            case TextureColorGamut::Rec709: return named(Color::Primaries::Rec709);
            case TextureColorGamut::DisplayP3: return named(Color::Primaries::P3D65);
            case TextureColorGamut::Rec2020: return named(Color::Primaries::Rec2020);
            case TextureColorGamut::AcesCg: return named(Color::Primaries::Ap1);
            case TextureColorGamut::Custom: break;
            }
            Mat3 matrix;
            for (size_t row = 0; row < 3; ++row) {
                for (size_t column = 0; column < 3; ++column)
                    matrix.rows[row][column] = customToXyzD50[row * 3 + column];
            }
            // An ICC matrix profile's colorants are relative to the D50 white.
            return { matrix, D50WhiteXyz };
        }

        [[nodiscard]] std::array<double, 9> flatten(const Mat3& matrix) noexcept {
            std::array<double, 9> flat{};
            for (size_t row = 0; row < 3; ++row) {
                for (size_t column = 0; column < 3; ++column)
                    flat[row * 3 + column] = matrix.rows[row][column];
            }
            return flat;
        }

    } // namespace

    std::array<double, 9> textureGamutMatrix(const TextureGamutSettings& settings) noexcept {
        if (settings.source == settings.storage &&
            settings.source != TextureColorGamut::Custom)
            return flatten(Color::identityMatrix());
        if (settings.source == TextureColorGamut::Rec709 &&
            settings.storage == TextureColorGamut::AcesCg) {
            // The frozen matrix, column by column.
            const Color::Rgb r = Color::linearSrgbToAcesCg({ 1.0, 0.0, 0.0 });
            const Color::Rgb g = Color::linearSrgbToAcesCg({ 0.0, 1.0, 0.0 });
            const Color::Rgb b = Color::linearSrgbToAcesCg({ 0.0, 0.0, 1.0 });
            return { r.r, g.r, b.r, r.g, g.g, b.g, r.b, g.b, b.b };
        }
        const GamutBasis source = basisOf(settings.source, settings.sourceToXyzD50);
        const GamutBasis storage = basisOf(settings.storage, {});
        const Mat3 adaptation = Color::chromaticAdaptationMatrix(source.whiteXyz,
            storage.whiteXyz, Color::AdaptationMethod::Bradford);
        return flatten(Color::multiply(Color::inverse(storage.rgbToXyz),
            Color::multiply(adaptation, source.rgbToXyz)));
    }

    void convertTextureGamut(FloatRgbaImage& image, const TextureGamutSettings& settings,
        bool srgbEncoded) {
        if (settings.isDefault()) return;
        const std::array<double, 9> m = textureGamutMatrix(settings);
        const size_t texels = static_cast<size_t>(image.width) * image.height;
        for (size_t texel = 0; texel < texels; ++texel) {
            float* rgba = image.rgba.data() + texel * 4;
            double rgb[3] = { rgba[0], rgba[1], rgba[2] };
            if (srgbEncoded) {
                for (double& channel : rgb) {
                    const double encoded = std::clamp(channel, 0.0, 1.0);
                    channel = settings.sourceGamma != 0.0f
                        ? std::pow(encoded, static_cast<double>(settings.sourceGamma))
                        : Color::decodeSrgb(encoded);
                }
            }
            for (size_t row = 0; row < 3; ++row) {
                // Storage is unsigned normalised: a colour outside the storage
                // gamut is clipped per channel.
                const double value = std::clamp(m[row * 3] * rgb[0] +
                    m[row * 3 + 1] * rgb[1] + m[row * 3 + 2] * rgb[2], 0.0, 1.0);
                rgba[row] = static_cast<float>(srgbEncoded ? Color::encodeSrgb(value) : value);
            }
        }
    }

} // namespace Iridium
