#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Iridium {

    // M7-AF: anisotropic filtering of material textures (samplers marked
    // SamplerAnisotropy::TextureQuality). The product default is 16x; the
    // measurement route pins 1 (off) through Get-M7REngineBaseArgs so the
    // frozen capture sets stay byte-identical. Levels are powers of two.
    inline constexpr uint32_t DefaultTextureAnisotropy = 16u;
    inline constexpr uint32_t MaximumTextureAnisotropy = 16u;

    [[nodiscard]] constexpr bool validTextureAnisotropy(uint32_t level) noexcept {
        return level >= 1u && level <= MaximumTextureAnisotropy &&
            (level & (level - 1u)) == 0u;
    }

    // The level a device applies: the request clamped to the device's
    // maxSamplerAnisotropy (rounded down to a whole level), never below 1.
    [[nodiscard]] inline uint32_t effectiveTextureAnisotropy(
        uint32_t requested, float deviceMaximum) noexcept {
        const float limit = std::isfinite(deviceMaximum) ? deviceMaximum : 1.0f;
        const uint32_t deviceLevel = static_cast<uint32_t>(
            std::clamp(std::floor(limit), 1.0f, static_cast<float>(MaximumTextureAnisotropy)));
        return std::clamp(requested, 1u, deviceLevel);
    }

} // namespace Iridium
