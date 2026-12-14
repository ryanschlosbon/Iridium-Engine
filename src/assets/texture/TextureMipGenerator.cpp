#include "assets/texture/TextureMipGenerator.h"

#include "assets/cooker/CookJobs.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <vector>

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

        // M7.9.2e (C1): the mip filter. Each level is a separable Kaiser-
        // windowed sinc reduction of the previous level (radius 3 output
        // texels, alpha 4: the widely used NVTT default), which keeps detail
        // the 2x2 box blurs away. Odd and non-power-of-two sizes resample
        // over the whole source extent (scale = in / out per axis) instead of
        // dropping the last row or column. Taps past an edge mirror back into
        // the image. Each pass clamps its result to the range of the source
        // texels under the output texel, so the sharpening lobes cannot ring
        // past the local values (no halos, no negative colors).
        //
        // The chain filters a working copy of every level:
        // - sRGB color is filtered in linear light and encoded once per level
        //   (B2), never decoded again from an encoded level;
        // - normals are filtered as unnormalized vectors and normalized only
        //   in the output, so every level points along the true average of
        //   the base normals beneath it;
        // - color with straight or coverage alpha is weighted by alpha (plus a
        //   small bias that keeps fully transparent areas at their own
        //   average), so transparent texels do not bleed their color into
        //   visible ones;
        // - coverage alpha is rescaled in the output only, so the rescale of
        //   one level does not compound into the next.
        constexpr double kKaiserRadius = 3.0;
        constexpr double kKaiserAlpha = 4.0;
        constexpr float kAlphaWeightBias = 1.0f / 255.0f;
        // Texels at or below this alpha do not bound the color clamp.
        constexpr float kVisibleAlpha = 0.5f / 255.0f;
        // Output texels per band; a band also filters the source rows its
        // vertical taps reach past its edges.
        constexpr size_t kFilterBandPixels = 65536;

        double besselI0(double x) noexcept {
            double sum = 1.0;
            double term = 1.0;
            const double quarterSquare = x * x * 0.25;
            for (int k = 1; k < 64 && term > sum * 1e-17; ++k) {
                term *= quarterSquare / (static_cast<double>(k) * k);
                sum += term;
            }
            return sum;
        }

        double kaiserSinc(double x) noexcept {
            x = std::abs(x);
            if (x >= kKaiserRadius) return 0.0;
            constexpr double pi = 3.14159265358979323846;
            const double sinc = x < 1e-9 ? 1.0 : std::sin(pi * x) / (pi * x);
            const double ratio = x / kKaiserRadius;
            return sinc * besselI0(kKaiserAlpha * std::sqrt(1.0 - ratio * ratio)) /
                besselI0(kKaiserAlpha);
        }

        uint32_t mirrorIndex(int64_t index, uint32_t size) noexcept {
            const int64_t period = static_cast<int64_t>(size) * 2;
            int64_t wrapped = index % period;
            if (wrapped < 0) wrapped += period;
            return static_cast<uint32_t>(
                wrapped < size ? wrapped : period - 1 - wrapped);
        }

        // The taps of one axis. Output texel i reads the contiguous unmirrored
        // source indices [first[i], first[i] + count[i]); `source` holds each
        // tap's mirrored index. The clamp range [low[i], high[i]] is the
        // source texels whose centers lie under the output texel.
        struct AxisTaps {
            std::vector<int64_t> first;
            std::vector<uint32_t> count;
            std::vector<size_t> offset;
            std::vector<uint32_t> source;
            std::vector<float> weight;
            std::vector<uint32_t> low;
            std::vector<uint32_t> high;
        };

        AxisTaps buildAxisTaps(uint32_t in, uint32_t out) {
            AxisTaps taps;
            taps.first.resize(out);
            taps.count.resize(out);
            taps.offset.resize(out);
            taps.low.resize(out);
            taps.high.resize(out);
            const double scale = static_cast<double>(in) / out;
            std::vector<double> weights;
            for (uint32_t i = 0; i < out; ++i) {
                taps.low[i] = static_cast<uint32_t>(
                    static_cast<uint64_t>(i) * in / out);
                taps.high[i] = static_cast<uint32_t>(
                    ((static_cast<uint64_t>(i) + 1) * in + out - 1) / out - 1);
                taps.offset[i] = taps.weight.size();
                if (in == out) {
                    taps.first[i] = i;
                    taps.count[i] = 1;
                    taps.source.push_back(i);
                    taps.weight.push_back(1.0f);
                    continue;
                }
                const double center = (i + 0.5) * scale - 0.5;
                const double reach = kKaiserRadius * scale;
                int64_t first = static_cast<int64_t>(std::ceil(center - reach));
                int64_t last = static_cast<int64_t>(std::floor(center + reach));
                weights.clear();
                double total = 0.0;
                for (int64_t j = first; j <= last; ++j) {
                    const double value = kaiserSinc((j - center) / scale);
                    weights.push_back(value);
                    total += value;
                }
                // Trim zero taps at both ends.
                size_t begin = 0;
                size_t end = weights.size();
                while (begin < end && weights[begin] == 0.0) ++begin;
                while (end > begin && weights[end - 1] == 0.0) --end;
                taps.first[i] = first + static_cast<int64_t>(begin);
                taps.count[i] = static_cast<uint32_t>(end - begin);
                for (size_t t = begin; t < end; ++t) {
                    taps.source.push_back(mirrorIndex(first + static_cast<int64_t>(t), in));
                    taps.weight.push_back(static_cast<float>(weights[t] / total));
                }
            }
            return taps;
        }

        bool alphaWeighted(const TextureImportSettings& settings) noexcept {
            return settings.semantic != TextureSemantic::Normal &&
                settings.alphaMode != TextureAlphaMode::Opaque;
        }

        // The working representation is the output itself for linear,
        // opaque, non-normal textures; the chain then filters the previous
        // output level directly.
        bool workingIsOutput(const TextureImportSettings& settings) noexcept {
            return settings.semantic != TextureSemantic::Normal &&
                settings.viewColorSpace != TextureViewColorSpace::sRGB &&
                !alphaWeighted(settings);
        }

        // One row of the base level in the working representation.
        void baseRowToWorking(const FloatRgbaImage& base, uint32_t row,
            const TextureImportSettings& settings, float* working) {
            const SrgbByteTable& table = srgbByteTable();
            const float* source = base.rgba.data() + static_cast<size_t>(row) * base.width * 4;
            const bool normal = settings.semantic == TextureSemantic::Normal;
            const bool srgb = !normal &&
                settings.viewColorSpace == TextureViewColorSpace::sRGB;
            const bool weighted = alphaWeighted(settings);
            for (uint32_t x = 0; x < base.width; ++x) {
                const float* in = source + static_cast<size_t>(x) * 4;
                float* out = working + static_cast<size_t>(x) * 4;
                if (normal) {
                    out[0] = in[0] * 2.0f - 1.0f;
                    out[1] = in[1] * 2.0f - 1.0f;
                    out[2] = in[2] * 2.0f - 1.0f;
                } else if (srgb) {
                    out[0] = srgbToLinearFast(table, in[0]);
                    out[1] = srgbToLinearFast(table, in[1]);
                    out[2] = srgbToLinearFast(table, in[2]);
                } else {
                    out[0] = in[0];
                    out[1] = in[1];
                    out[2] = in[2];
                }
                out[3] = in[3];
                if (weighted) {
                    const float weight = std::max(out[3], 0.0f) + kAlphaWeightBias;
                    out[0] *= weight;
                    out[1] *= weight;
                    out[2] *= weight;
                }
            }
        }

        void workingToOutput(const float* working, float* output,
            const TextureImportSettings& settings) noexcept {
            if (settings.semantic == TextureSemantic::Normal) {
                float nx = working[0];
                float ny = working[1];
                float nz = working[2];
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
                output[0] = nx * 0.5f + 0.5f;
                output[1] = ny * 0.5f + 0.5f;
                output[2] = nz * 0.5f + 0.5f;
                output[3] = working[3];
                return;
            }
            float rgb[3] = { working[0], working[1], working[2] };
            if (alphaWeighted(settings)) {
                const float weight = std::max(working[3], 0.0f) + kAlphaWeightBias;
                for (float& channel : rgb) channel /= weight;
            }
            const bool srgb = settings.viewColorSpace == TextureViewColorSpace::sRGB;
            for (uint32_t channel = 0; channel < 3; ++channel) {
                output[channel] = srgb ? linearToSrgb(rgb[channel]) : rgb[channel];
            }
            output[3] = working[3];
        }

        // Alpha-weighted color: the per-channel clamp bounds the weighted
        // color and the alpha separately, so their ratio can still leave the
        // colors under the output texel where the alpha has a hard edge.
        // Clamp the straight color to the straight colors of the visible
        // footprint texels as well (when any are visible).
        struct VisibleColorRange {
            float low[3] = { 0.0f, 0.0f, 0.0f };
            float high[3] = { 0.0f, 0.0f, 0.0f };
            bool any = false;

            void add(const float* texel) noexcept {
                if (!(texel[3] > kVisibleAlpha)) return;
                const float weight = texel[3] + kAlphaWeightBias;
                for (uint32_t c = 0; c < 3; ++c) {
                    const float color = texel[c] / weight;
                    low[c] = any ? std::min(low[c], color) : color;
                    high[c] = any ? std::max(high[c], color) : color;
                }
                any = true;
            }

            void clamp(float* value) const noexcept {
                if (!any) return;
                const float weight = std::max(value[3], 0.0f) + kAlphaWeightBias;
                for (uint32_t c = 0; c < 3; ++c) {
                    value[c] = std::clamp(value[c] / weight, low[c], high[c]) * weight;
                }
            }
        };

        // Filters one source row horizontally into `out` (output width x 4),
        // clamped to the source range under each output texel.
        void filterRow(const float* row, const AxisTaps& taps, uint32_t width,
            bool weighted, float* out) noexcept {
            for (uint32_t x = 0; x < width; ++x) {
                float sum[4] = {};
                const size_t offset = taps.offset[x];
                for (uint32_t t = 0; t < taps.count[x]; ++t) {
                    const float weight = taps.weight[offset + t];
                    const float* texel = row + static_cast<size_t>(taps.source[offset + t]) * 4;
                    sum[0] += weight * texel[0];
                    sum[1] += weight * texel[1];
                    sum[2] += weight * texel[2];
                    sum[3] += weight * texel[3];
                }
                const float* lowTexel = row + static_cast<size_t>(taps.low[x]) * 4;
                float low[4] = { lowTexel[0], lowTexel[1], lowTexel[2], lowTexel[3] };
                float high[4] = { low[0], low[1], low[2], low[3] };
                VisibleColorRange visible;
                if (weighted) visible.add(lowTexel);
                for (uint32_t s = taps.low[x] + 1; s <= taps.high[x]; ++s) {
                    const float* texel = row + static_cast<size_t>(s) * 4;
                    for (uint32_t c = 0; c < 4; ++c) {
                        low[c] = std::min(low[c], texel[c]);
                        high[c] = std::max(high[c], texel[c]);
                    }
                    if (weighted) visible.add(texel);
                }
                float* target = out + static_cast<size_t>(x) * 4;
                for (uint32_t c = 0; c < 4; ++c) {
                    target[c] = std::clamp(sum[c], low[c], high[c]);
                }
                visible.clamp(target);
            }
        }

        // Output rows [firstRow, lastRow) of the next level. `source` is the
        // previous level's working image, or null for the base level (read
        // from `base` and converted row by row). Writes the working texels
        // (unless the working image is the output) and the output texels.
        void filterLevelRows(const FloatRgbaImage* source, const FloatRgbaImage& base,
            const AxisTaps& horizontal, const AxisTaps& vertical,
            FloatRgbaImage* working, FloatRgbaImage& output,
            const TextureImportSettings& settings, size_t firstRow, size_t lastRow) {
            const uint32_t inWidth = source != nullptr ? source->width : base.width;
            const uint32_t outWidth = output.width;
            const int64_t rowBegin = vertical.first[firstRow];
            int64_t rowEnd = rowBegin;
            for (size_t y = firstRow; y < lastRow; ++y) {
                rowEnd = std::max(rowEnd, vertical.first[y] + vertical.count[y]);
            }
            const size_t rowStride = static_cast<size_t>(outWidth) * 4;
            const bool weighted = alphaWeighted(settings);
            std::vector<float> filtered(static_cast<size_t>(rowEnd - rowBegin) * rowStride);
            std::vector<float> converted;
            if (source == nullptr) converted.resize(static_cast<size_t>(inWidth) * 4);
            for (int64_t j = rowBegin; j < rowEnd; ++j) {
                const uint32_t row = mirrorIndex(j, source != nullptr ? source->height : base.height);
                const float* rowData;
                if (source != nullptr) {
                    rowData = source->rgba.data() + static_cast<size_t>(row) * inWidth * 4;
                } else {
                    baseRowToWorking(base, row, settings, converted.data());
                    rowData = converted.data();
                }
                filterRow(rowData, horizontal, outWidth, weighted,
                    filtered.data() + static_cast<size_t>(j - rowBegin) * rowStride);
            }
            for (size_t y = firstRow; y < lastRow; ++y) {
                const size_t offset = vertical.offset[y];
                const float* lowRow = filtered.data() +
                    static_cast<size_t>(vertical.low[y] - rowBegin) * rowStride;
                for (uint32_t x = 0; x < outWidth; ++x) {
                    float sum[4] = {};
                    for (uint32_t t = 0; t < vertical.count[y]; ++t) {
                        const float weight = vertical.weight[offset + t];
                        const float* texel = filtered.data() +
                            static_cast<size_t>(vertical.first[y] + t - rowBegin) * rowStride +
                            static_cast<size_t>(x) * 4;
                        sum[0] += weight * texel[0];
                        sum[1] += weight * texel[1];
                        sum[2] += weight * texel[2];
                        sum[3] += weight * texel[3];
                    }
                    float low[4];
                    float high[4];
                    const float* lowTexel = lowRow + static_cast<size_t>(x) * 4;
                    for (uint32_t c = 0; c < 4; ++c) {
                        low[c] = high[c] = lowTexel[c];
                    }
                    VisibleColorRange visible;
                    if (weighted) visible.add(lowTexel);
                    for (uint32_t r = vertical.low[y] + 1; r <= vertical.high[y]; ++r) {
                        const float* texel = filtered.data() +
                            static_cast<size_t>(r - rowBegin) * rowStride +
                            static_cast<size_t>(x) * 4;
                        for (uint32_t c = 0; c < 4; ++c) {
                            low[c] = std::min(low[c], texel[c]);
                            high[c] = std::max(high[c], texel[c]);
                        }
                        if (weighted) visible.add(texel);
                    }
                    float value[4];
                    for (uint32_t c = 0; c < 4; ++c) {
                        value[c] = std::clamp(sum[c], low[c], high[c]);
                    }
                    visible.clamp(value);
                    const size_t texel = (y * outWidth + x) * 4;
                    if (working != nullptr) {
                        std::copy(value, value + 4, working->rgba.begin() + texel);
                        workingToOutput(value, output.rgba.data() + texel, settings);
                    } else {
                        std::copy(value, value + 4, output.rgba.begin() + texel);
                    }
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
        const FloatRgbaImage& source, const TextureImportSettings& settings,
        std::stop_token stopToken) {
        return generateTextureMipChain(FloatRgbaImage(source), settings,
            std::move(stopToken));
    }

    std::vector<FloatRgbaImage> generateTextureMipChain(
        FloatRgbaImage&& source, const TextureImportSettings& settings,
        std::stop_token stopToken) {
        // Bands skip their work once a stop is requested; the level then
        // throws instead of using the partial output.
        const auto throwIfStopped = [&stopToken] {
            if (stopToken.stop_requested())
                throw std::runtime_error("Texture cook was cancelled.");
        };
        throwIfStopped();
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
                    if (stopToken.stop_requested()) return;
                    prepareBaseRows(base, settings, first, last);
                }, "asset.texture.mips.base");
            throwIfStopped();
        }
        if (settings.mipPolicy != TextureMipPolicy::FullChain) return result;

        const double sourceCoverage = settings.alphaMode == TextureAlphaMode::Coverage
            ? alphaCoverage(result.front(), settings.alphaCoverageThreshold) : 0.0;
        const bool separateWorking = !workingIsOutput(settings);
        // The previous level's working image; empty while filtering the base.
        FloatRgbaImage previous;
        bool fromBase = true;
        while (result.back().width > 1 || result.back().height > 1) {
            const uint32_t inWidth = result.back().width;
            const uint32_t inHeight = result.back().height;
            FloatRgbaImage output;
            output.width = std::max(1u, inWidth / 2);
            output.height = std::max(1u, inHeight / 2);
            output.rgba.resize(static_cast<size_t>(output.width) * output.height * 4);
            const bool last = output.width == 1 && output.height == 1;
            FloatRgbaImage working;
            if (separateWorking && !last) {
                working.width = output.width;
                working.height = output.height;
                working.rgba.resize(output.rgba.size());
            }
            const AxisTaps horizontal = buildAxisTaps(inWidth, output.width);
            const AxisTaps vertical = buildAxisTaps(inHeight, output.height);
            // A separate working chain starts from the base (converted row by
            // row); otherwise the previous output level is the source.
            const FloatRgbaImage* source = separateWorking
                ? (fromBase ? nullptr : &previous)
                : &result.back();
            FloatRgbaImage scratch;
            FloatRgbaImage* workingTarget = separateWorking
                ? (last ? &scratch : &working) : nullptr;
            if (workingTarget == &scratch) {
                scratch.width = output.width;
                scratch.height = output.height;
                scratch.rgba.resize(output.rgba.size());
            }
            const size_t rows = (std::max<size_t>)(
                1, kFilterBandPixels / (std::max)(output.width, 1u));
            runCookBands(output.height, rows, [&](size_t first, size_t lastRow) {
                if (stopToken.stop_requested()) return;
                filterLevelRows(source, result.front(), horizontal, vertical,
                    workingTarget, output, settings, first, lastRow);
            }, "asset.texture.mips.level");
            throwIfStopped();
            if (settings.alphaMode == TextureAlphaMode::Coverage) {
                preserveCoverage(output, settings.alphaCoverageThreshold, sourceCoverage);
            }
            result.push_back(std::move(output));
            if (separateWorking) {
                previous = std::move(working);
                fromBase = false;
            }
        }
        return result;
    }

} // namespace Iridium
