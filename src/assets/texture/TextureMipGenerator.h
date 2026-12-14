#pragma once

#include "assets/texture/TextureProduct.h"

#include <cstdint>
#include <stop_token>
#include <vector>

namespace Iridium {

    struct FloatRgbaImage {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<float> rgba;

        bool operator==(const FloatRgbaImage&) const = default;
    };

    // Level 0 is the source after its alpha policy and (normal maps) normal
    // canonicalization. Each further level is a Kaiser-windowed reduction of
    // the one above, filtered in linear light (sRGB color), as unnormalized
    // vectors (normals) or alpha-weighted (straight/coverage alpha), with a
    // ringing clamp (M7.9.2e). Runs as row bands on the calling thread's task
    // system when it has one (M7.9.2d); the bytes are the same either way.
    // A stop request skips the remaining bands and throws (M7.9.4), so a
    // superseded cook does not finish a 4K chain first.
    [[nodiscard]] std::vector<FloatRgbaImage> generateTextureMipChain(
        const FloatRgbaImage& source, const TextureImportSettings& settings,
        std::stop_token stopToken = {});
    // Takes the source's storage as level 0 instead of copying it.
    [[nodiscard]] std::vector<FloatRgbaImage> generateTextureMipChain(
        FloatRgbaImage&& source, const TextureImportSettings& settings,
        std::stop_token stopToken = {});
    [[nodiscard]] double alphaCoverage(
        const FloatRgbaImage& image, float threshold) noexcept;

} // namespace Iridium
