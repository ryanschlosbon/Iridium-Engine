#include "assets/texture/TextureRoughnessVariance.h"

#include "assets/cooker/CookJobs.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace Iridium {

    namespace {

        // Rows per band: about this many texels, as in the mip generator.
        // Every value is computed as a serial pass would, so the band split
        // never changes the bytes.
        constexpr size_t kBandPixels = 65536;

        size_t bandRows(uint32_t width) noexcept {
            return (std::max<size_t>)(1, kBandPixels / (std::max)(width, 1u));
        }

        // Three floats per texel.
        struct VectorImage {
            uint32_t width = 0;
            uint32_t height = 0;
            std::vector<float> xyz;
        };

        // Area-weighted resampling along one axis: output texel i covers
        // source texels [i * in / out, (i + 1) * in / out), each weighted by
        // its overlap. Exact means of means when the sizes halve.
        struct AreaTaps {
            std::vector<uint32_t> first;
            std::vector<uint32_t> count;
            std::vector<uint32_t> offset;
            std::vector<float> weight;
        };

        AreaTaps buildAreaTaps(uint32_t in, uint32_t out) {
            AreaTaps taps;
            taps.first.resize(out);
            taps.count.resize(out);
            taps.offset.resize(out);
            const double scale = static_cast<double>(in) / out;
            for (uint32_t i = 0; i < out; ++i) {
                const double low = i * scale;
                const double high = (i + 1) * scale;
                const uint32_t first = static_cast<uint32_t>(std::floor(low));
                const uint32_t last = (std::min)(in - 1,
                    static_cast<uint32_t>(std::ceil(high)) - 1u);
                taps.first[i] = first;
                taps.count[i] = last - first + 1u;
                taps.offset[i] = static_cast<uint32_t>(taps.weight.size());
                double total = 0.0;
                const size_t begin = taps.weight.size();
                for (uint32_t source = first; source <= last; ++source) {
                    const double overlap =
                        (std::min)(high, source + 1.0) - (std::max)(low,
                            static_cast<double>(source));
                    const double value = (std::max)(overlap, 0.0);
                    taps.weight.push_back(static_cast<float>(value));
                    total += value;
                }
                for (size_t index = begin; index < taps.weight.size(); ++index) {
                    taps.weight[index] = static_cast<float>(
                        taps.weight[index] / total);
                }
            }
            return taps;
        }

        VectorImage resampleArea(const VectorImage& source,
            uint32_t width, uint32_t height) {
            const AreaTaps horizontal = buildAreaTaps(source.width, width);
            const AreaTaps vertical = buildAreaTaps(source.height, height);
            VectorImage rows{ width, source.height, {} };
            rows.xyz.resize(static_cast<size_t>(width) * source.height * 3);
            runCookBands(source.height, bandRows(source.width),
                [&](size_t first, size_t last) {
                    for (size_t y = first; y < last; ++y) {
                        const float* in = source.xyz.data() + y * source.width * 3;
                        float* out = rows.xyz.data() + y * width * 3;
                        for (uint32_t x = 0; x < width; ++x) {
                            float sum[3]{};
                            const float* weight =
                                horizontal.weight.data() + horizontal.offset[x];
                            for (uint32_t tap = 0; tap < horizontal.count[x]; ++tap) {
                                const float* texel =
                                    in + (horizontal.first[x] + tap) * 3;
                                sum[0] += texel[0] * weight[tap];
                                sum[1] += texel[1] * weight[tap];
                                sum[2] += texel[2] * weight[tap];
                            }
                            out[x * 3] = sum[0];
                            out[x * 3 + 1] = sum[1];
                            out[x * 3 + 2] = sum[2];
                        }
                    }
                }, "asset.texture.roughness.resample");
            VectorImage result{ width, height, {} };
            result.xyz.resize(static_cast<size_t>(width) * height * 3);
            runCookBands(height, bandRows(width),
                [&](size_t first, size_t last) {
                    for (size_t y = first; y < last; ++y) {
                        float* out = result.xyz.data() + y * width * 3;
                        const float* weight =
                            vertical.weight.data() + vertical.offset[y];
                        for (uint32_t x = 0; x < width; ++x) {
                            float sum[3]{};
                            for (uint32_t tap = 0; tap < vertical.count[y]; ++tap) {
                                const float* texel = rows.xyz.data() +
                                    ((vertical.first[y] + tap) * size_t{ width } + x) * 3;
                                sum[0] += texel[0] * weight[tap];
                                sum[1] += texel[1] * weight[tap];
                                sum[2] += texel[2] * weight[tap];
                            }
                            out[x * 3] = sum[0];
                            out[x * 3 + 1] = sum[1];
                            out[x * 3 + 2] = sum[2];
                        }
                    }
                }, "asset.texture.roughness.resample");
            return result;
        }

        // The normal map's unit normals as the runtime shades them: XY from
        // the image, Z reconstructed, normalized; then XY scaled and the
        // result normalized again.
        VectorImage scaledUnitNormals(const FloatRgbaImage& source, float scale) {
            VectorImage result{ source.width, source.height, {} };
            result.xyz.resize(static_cast<size_t>(source.width) * source.height * 3);
            runCookBands(source.height, bandRows(source.width),
                [&](size_t first, size_t last) {
                    for (size_t texel = first * source.width;
                        texel < last * source.width; ++texel) {
                        float x = source.rgba[texel * 4] * 2.0f - 1.0f;
                        float y = source.rgba[texel * 4 + 1] * 2.0f - 1.0f;
                        float z = std::sqrt((std::max)(0.0f, 1.0f - x * x - y * y));
                        float length = std::sqrt(x * x + y * y + z * z);
                        if (length > 1e-8f) {
                            x /= length;
                            y /= length;
                            z /= length;
                        } else {
                            x = 0.0f;
                            y = 0.0f;
                            z = 1.0f;
                        }
                        x *= scale;
                        y *= scale;
                        length = std::sqrt(x * x + y * y + z * z);
                        if (length > 1e-8f) {
                            x /= length;
                            y /= length;
                            z /= length;
                        } else {
                            x = 0.0f;
                            y = 0.0f;
                            z = 1.0f;
                        }
                        result.xyz[texel * 3] = x;
                        result.xyz[texel * 3 + 1] = y;
                        result.xyz[texel * 3 + 2] = z;
                    }
                }, "asset.texture.roughness.normals");
            return result;
        }

        // A 1-2-1 tent in each axis (edges clamp), as rows of floats.
        std::vector<float> tentFilter(const std::vector<float>& values,
            uint32_t width, uint32_t height) {
            std::vector<float> rows(values.size());
            runCookBands(height, bandRows(width), [&](size_t first, size_t last) {
                for (size_t y = first; y < last; ++y) {
                    const float* in = values.data() + y * width;
                    float* out = rows.data() + y * width;
                    for (uint32_t x = 0; x < width; ++x) {
                        const float left = in[x > 0 ? x - 1 : 0];
                        const float right = in[x + 1 < width ? x + 1 : width - 1];
                        out[x] = 0.25f * left + 0.5f * in[x] + 0.25f * right;
                    }
                }
            }, "asset.texture.roughness.tent");
            std::vector<float> result(values.size());
            runCookBands(height, bandRows(width), [&](size_t first, size_t last) {
                for (size_t y = first; y < last; ++y) {
                    const float* up = rows.data() + (y > 0 ? y - 1 : 0) * width;
                    const float* row = rows.data() + y * width;
                    const float* down = rows.data() +
                        (y + 1 < height ? y + 1 : height - 1) * size_t{ width };
                    float* out = result.data() + y * width;
                    for (uint32_t x = 0; x < width; ++x) {
                        out[x] = 0.25f * up[x] + 0.5f * row[x] + 0.25f * down[x];
                    }
                }
            }, "asset.texture.roughness.tent");
            return result;
        }

        // Slope variance of the normals whose mean has length r (vMF fit).
        float normalVariance(float r) noexcept {
            if (r >= 1.0f) return 0.0f;
            if (r <= 1e-4f) return 1.0f;
            const float kappa = (3.0f * r - r * r * r) / (1.0f - r * r);
            return 2.0f / kappa;
        }

    } // namespace

    std::vector<FloatRgbaImage> constantRoughnessChain(
        uint32_t width, uint32_t height) {
        if (width == 0 || height == 0) {
            throw std::runtime_error("Roughness chain needs a non-empty extent.");
        }
        std::vector<FloatRgbaImage> chain;
        while (true) {
            FloatRgbaImage level{ width, height, {} };
            level.rgba.assign(static_cast<size_t>(width) * height * 4, 1.0f);
            chain.push_back(std::move(level));
            if (width == 1 && height == 1) break;
            width = (std::max)(1u, width / 2);
            height = (std::max)(1u, height / 2);
        }
        return chain;
    }

    void applyRoughnessVariance(std::vector<FloatRgbaImage>& mips,
        const FloatRgbaImage& normalSource,
        const TextureRoughnessVarianceSettings& settings) {
        if (mips.empty()) return;
        if (normalSource.width == 0 || normalSource.height == 0 ||
            normalSource.rgba.size() !=
                static_cast<size_t>(normalSource.width) * normalSource.height * 4) {
            throw std::runtime_error("Roughness variance needs a decoded normal image.");
        }
        const float factor = settings.roughnessFactor;
        for (FloatRgbaImage& level : mips) {
            runCookBands(level.height, bandRows(level.width),
                [&](size_t first, size_t last) {
                    for (size_t texel = first * level.width;
                        texel < last * level.width; ++texel) {
                        float& g = level.rgba[texel * 4 + 1];
                        g = std::clamp(g * factor, 0.0f, 1.0f);
                    }
                }, "asset.texture.roughness.factor");
        }
        if (mips.size() < 2 || settings.strength <= 0.0f) return;

        // The mean scaled normal at each roughness level's extent, each
        // level averaged from the one above.
        VectorImage mean = scaledUnitNormals(normalSource, settings.normalScale);
        if (mean.width != mips.front().width || mean.height != mips.front().height) {
            mean = resampleArea(mean, mips.front().width, mips.front().height);
        }
        const float strength = settings.strength;
        for (size_t index = 1; index < mips.size(); ++index) {
            FloatRgbaImage& level = mips[index];
            mean = resampleArea(mean, level.width, level.height);
            std::vector<float> variance(static_cast<size_t>(level.width) * level.height);
            runCookBands(level.height, bandRows(level.width),
                [&](size_t first, size_t last) {
                    for (size_t texel = first * level.width;
                        texel < last * level.width; ++texel) {
                        const float* n = mean.xyz.data() + texel * 3;
                        variance[texel] = normalVariance(std::sqrt(
                            n[0] * n[0] + n[1] * n[1] + n[2] * n[2]));
                    }
                }, "asset.texture.roughness.variance");
            // Sparse normal detail (flakes, specks) puts its variance on a
            // few texels, which reads as grain in the roughness. A texel's
            // footprint when sampled spans its neighbours too, so the added
            // variance is averaged over them (still in alpha squared).
            variance = tentFilter(variance, level.width, level.height);
            runCookBands(level.height, bandRows(level.width),
                [&](size_t first, size_t last) {
                    for (size_t texel = first * level.width;
                        texel < last * level.width; ++texel) {
                        float& g = level.rgba[texel * 4 + 1];
                        const float alpha = g * g;
                        const float alphaSquared = (std::min)(1.0f,
                            alpha * alpha + strength * variance[texel]);
                        g = std::sqrt(std::sqrt(alphaSquared));
                    }
                }, "asset.texture.roughness.apply");
        }
    }

} // namespace Iridium
