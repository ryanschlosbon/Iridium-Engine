#include "assets/texture/TextureMipGenerator.h"

#include "assets/cooker/CookJobs.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace Iridium {

    namespace {
        float srgbToLinear(float value) noexcept {
            value = std::clamp(value, 0.0f, 1.0f);
            return value <= 0.04045f
                ? value / 12.92f
                : std::pow((value + 0.055f) / 1.055f, 2.4f);
        }

        float linearToSrgb(float value) noexcept {
            value = std::max(value, 0.0f);
            return value <= 0.0031308f
                ? value * 12.92f
                : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
        }

        // M7.9.2d: srgbToLinear of 8-bit source values from a table. A
        // source decoded from 8 bits per channel holds k/255 as either
        // k / 255.0f or k * (1.0f / 255.0f) (the decoder's rounding decides
        // which); both candidates map through srgbToLinear itself, and any
        // other value computes directly, so the result is bit-identical to
        // srgbToLinear for every input.
        struct SrgbByteTable {
            std::array<float, 256> divided{};
            std::array<float, 256> dividedLinear{};
            std::array<float, 256> scaled{};
            std::array<float, 256> scaledLinear{};

            SrgbByteTable() {
                // Scalar on purpose: a vectorized pow may round differently.
#if defined(_MSC_VER)
#pragma loop(no_vector)
#endif
                for (uint32_t k = 0; k < 256; ++k) {
                    divided[k] = static_cast<float>(k) / 255.0f;
                    dividedLinear[k] = srgbToLinear(divided[k]);
                    scaled[k] = static_cast<float>(k) * (1.0f / 255.0f);
                    scaledLinear[k] = srgbToLinear(scaled[k]);
                }
            }
        };

        const SrgbByteTable& srgbByteTable() {
            static const SrgbByteTable table;
            return table;
        }

        float srgbToLinearFast(const SrgbByteTable& table, float value) noexcept {
            if (value >= 0.0f && value <= 1.0f) {
                const uint32_t k = static_cast<uint32_t>(value * 255.0f + 0.5f);
                if (std::bit_cast<uint32_t>(table.divided[k]) ==
                    std::bit_cast<uint32_t>(value)) {
                    return table.dividedLinear[k];
                }
                if (std::bit_cast<uint32_t>(table.scaled[k]) ==
                    std::bit_cast<uint32_t>(value)) {
                    return table.scaledLinear[k];
                }
            }
            return srgbToLinear(value);
        }

        std::array<float, 4> texel(
            const FloatRgbaImage& image, uint32_t x, uint32_t y) {
            x = std::min(x, image.width - 1);
            y = std::min(y, image.height - 1);
            const size_t offset = (static_cast<size_t>(y) * image.width + x) * 4;
            return { image.rgba[offset], image.rgba[offset + 1],
                image.rgba[offset + 2], image.rgba[offset + 3] };
        }

        // M7.9.2d: the mip work runs in row bands on the cook job system.
        // Every output value is computed exactly as a serial pass would, so
        // the band split never changes the bytes.
        constexpr size_t kBandPixels = 65536;

        size_t bandRows(uint32_t width) noexcept {
            return (std::max<size_t>)(1, kBandPixels / (std::max)(width, 1u));
        }

        uint64_t countCovered(const FloatRgbaImage& image,
            float scale, float threshold) {
            const size_t rows = bandRows(image.width);
            std::vector<uint64_t> partial((image.height + rows - 1) / rows, 0);
            runCookBands(image.height, rows, [&](size_t first, size_t last) {
                uint64_t covered = 0;
                const size_t end = last * image.width * 4;
                for (size_t index = first * image.width * 4 + 3; index < end;
                    index += 4) {
                    if (std::clamp(image.rgba[index] * scale, 0.0f, 1.0f) >= threshold) {
                        ++covered;
                    }
                }
                partial[first / rows] = covered;
            }, "asset.texture.mips.coverage");
            uint64_t covered = 0;
            for (const uint64_t value : partial) covered += value;
            return covered;
        }

        void preserveCoverage(FloatRgbaImage& image,
            float threshold, double targetCoverage) {
            float low = 0.0f;
            float high = 16.0f;
            for (uint32_t iteration = 0; iteration < 20; ++iteration) {
                const float scale = (low + high) * 0.5f;
                const uint64_t covered = countCovered(image, scale, threshold);
                const double coverage = static_cast<double>(covered) /
                    (image.width * image.height);
                if (coverage < targetCoverage) low = scale;
                else high = scale;
            }
            // `high` is the smallest tested scale that still met the target.
            // Using the midpoint can land one ULP below the alpha threshold.
            const float scale = high;
            runCookBands(image.height, bandRows(image.width),
                [&](size_t first, size_t last) {
                    const size_t end = last * image.width * 4;
                    for (size_t index = first * image.width * 4 + 3; index < end;
                        index += 4) {
                        image.rgba[index] =
                            std::clamp(image.rgba[index] * scale, 0.0f, 1.0f);
                    }
                }, "asset.texture.mips.coverage");
        }

        // The base level's alpha policy and normal canonicalization, in place.
        void prepareBaseRows(FloatRgbaImage& image,
            const TextureImportSettings& settings, size_t firstRow, size_t lastRow) {
            const size_t end = lastRow * image.width * 4;
            for (size_t index = firstRow * image.width * 4; index < end; index += 4) {
                if (settings.alphaMode == TextureAlphaMode::Opaque) {
                    image.rgba[index + 3] = 1.0f;
                }
                if (settings.semantic != TextureSemantic::Normal) {
                    continue;
                }
                float nx = image.rgba[index] * 2.0f - 1.0f;
                float ny = image.rgba[index + 1] * 2.0f - 1.0f;
                if (settings.flipGreen) {
                    ny = -ny;
                }
                float nz = settings.reconstructNormalZ
                    ? std::sqrt(std::max(0.0f, 1.0f - nx * nx - ny * ny))
                    : image.rgba[index + 2] * 2.0f - 1.0f;
                const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (length > 1e-8f) {
                    nx /= length;
                    ny /= length;
                    nz /= length;
                } else {
                    nx = 0.0f;
                    ny = 0.0f;
                    nz = 1.0f;
                }
                image.rgba[index] = nx * 0.5f + 0.5f;
                image.rgba[index + 1] = ny * 0.5f + 0.5f;
                image.rgba[index + 2] = nz * 0.5f + 0.5f;
            }
        }

        // Output rows [firstRow, lastRow) of the 2x2 box reduction of `input`.
        void downsampleRows(const FloatRgbaImage& input, FloatRgbaImage& output,
            const TextureImportSettings& settings, size_t firstRow, size_t lastRow) {
            const SrgbByteTable& table = srgbByteTable();
            for (uint32_t y = static_cast<uint32_t>(firstRow); y < lastRow; ++y) {
                for (uint32_t x = 0; x < output.width; ++x) {
                    std::array<std::array<float, 4>, 4> samples = {
                        texel(input, x * 2, y * 2),
                        texel(input, x * 2 + 1, y * 2),
                        texel(input, x * 2, y * 2 + 1),
                        texel(input, x * 2 + 1, y * 2 + 1),
                    };
                    std::array<float, 4> value{};
                    if (settings.semantic == TextureSemantic::Normal) {
                        for (auto sample : samples) {
                            const float nx = sample[0] * 2.0f - 1.0f;
                            const float ny = sample[1] * 2.0f - 1.0f;
                            const float nz = sample[2] * 2.0f - 1.0f;
                            value[0] += nx;
                            value[1] += ny;
                            value[2] += nz;
                            value[3] += sample[3] * 0.25f;
                        }
                        const float length = std::sqrt(value[0] * value[0] +
                            value[1] * value[1] + value[2] * value[2]);
                        if (length > 1e-8f) {
                            value[0] /= length;
                            value[1] /= length;
                            value[2] /= length;
                        } else {
                            value = { 0.0f, 0.0f, 1.0f, value[3] };
                        }
                        value[0] = value[0] * 0.5f + 0.5f;
                        value[1] = value[1] * 0.5f + 0.5f;
                        value[2] = value[2] * 0.5f + 0.5f;
                    } else {
                        for (auto sample : samples) {
                            for (uint32_t channel = 0; channel < 3; ++channel) {
                                value[channel] += settings.viewColorSpace ==
                                    TextureViewColorSpace::sRGB
                                    ? srgbToLinearFast(table, sample[channel]) * 0.25f
                                    : sample[channel] * 0.25f;
                            }
                            value[3] += sample[3] * 0.25f;
                        }
                        if (settings.viewColorSpace == TextureViewColorSpace::sRGB) {
                            for (uint32_t channel = 0; channel < 3; ++channel) {
                                value[channel] = linearToSrgb(value[channel]);
                            }
                        }
                    }
                    const size_t offset =
                        (static_cast<size_t>(y) * output.width + x) * 4;
                    std::copy(value.begin(), value.end(), output.rgba.begin() + offset);
                }
            }
        }
    }

    double alphaCoverage(const FloatRgbaImage& image, float threshold) noexcept {
        if (image.width == 0 || image.height == 0 ||
            image.rgba.size() != static_cast<size_t>(image.width) * image.height * 4) {
            return 0.0;
        }
        uint64_t covered = 0;
        for (size_t index = 3; index < image.rgba.size(); index += 4) {
            if (image.rgba[index] >= threshold) ++covered;
        }
        return static_cast<double>(covered) / (image.width * image.height);
    }

    std::vector<FloatRgbaImage> generateTextureMipChain(
        const FloatRgbaImage& source, const TextureImportSettings& settings) {
        return generateTextureMipChain(FloatRgbaImage(source), settings);
    }

    std::vector<FloatRgbaImage> generateTextureMipChain(
        FloatRgbaImage&& source, const TextureImportSettings& settings) {
        if (source.width == 0 || source.height == 0 ||
            source.rgba.size() != static_cast<size_t>(source.width) * source.height * 4) {
            throw std::invalid_argument("Texture source pixels do not match dimensions");
        }
        std::vector<FloatRgbaImage> result{ std::move(source) };
        FloatRgbaImage& base = result.front();
        if (settings.alphaMode == TextureAlphaMode::Opaque ||
            settings.semantic == TextureSemantic::Normal) {
            runCookBands(base.height, bandRows(base.width) * 4,
                [&](size_t first, size_t last) {
                    prepareBaseRows(base, settings, first, last);
                }, "asset.texture.mips.base");
        }
        if (settings.mipPolicy != TextureMipPolicy::FullChain) return result;

        const double sourceCoverage = settings.alphaMode == TextureAlphaMode::Coverage
            ? alphaCoverage(result.front(), settings.alphaCoverageThreshold) : 0.0;
        while (result.back().width > 1 || result.back().height > 1) {
            FloatRgbaImage output;
            output.width = std::max(1u, result.back().width / 2);
            output.height = std::max(1u, result.back().height / 2);
            output.rgba.resize(static_cast<size_t>(output.width) * output.height * 4);
            const FloatRgbaImage& input = result.back();
            runCookBands(output.height, bandRows(output.width),
                [&](size_t first, size_t last) {
                    downsampleRows(input, output, settings, first, last);
                }, "asset.texture.mips.level");
            if (settings.alphaMode == TextureAlphaMode::Coverage) {
                preserveCoverage(output, settings.alphaCoverageThreshold, sourceCoverage);
            }
            result.push_back(std::move(output));
        }
        return result;
    }

} // namespace Iridium
