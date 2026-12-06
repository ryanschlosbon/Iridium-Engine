#pragma once

#include "assets/texture/TextureProduct.h"

#include <cstdint>
#include <vector>

namespace Iridium {

    struct FloatRgbaImage {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<float> rgba;

        bool operator==(const FloatRgbaImage&) const = default;
    };

    // Level 0 is the source after its alpha policy and (normal maps) normal
    // canonicalization. Runs as row bands on the calling thread's task system
    // when it has one (M7.9.2d); the bytes are the same either way.
    [[nodiscard]] std::vector<FloatRgbaImage> generateTextureMipChain(
        const FloatRgbaImage& source, const TextureImportSettings& settings);
    // Takes the source's storage as level 0 instead of copying it.
    [[nodiscard]] std::vector<FloatRgbaImage> generateTextureMipChain(
        FloatRgbaImage&& source, const TextureImportSettings& settings);
    [[nodiscard]] double alphaCoverage(
        const FloatRgbaImage& image, float threshold) noexcept;

} // namespace Iridium
