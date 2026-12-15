#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace Iridium::Color {

    // A size^3 output LUT over the log2-offset shaper [2^minimumLog2, 2^maximumLog2].
    // Node (x, y, z) is texel ((y * size + z) * size + x): uploaded as a 3D texture
    // of size^3 it sits at texture coordinate (x, z, y) (output.frag lutTexel).
    // Nodes are RGBA32F (`rgba32f`) or, for engine-generated LUTs, RGBA16F half
    // bits (`rgba16f`, M9c C3); exactly one of the two is filled.
    struct AcesOutputLut {
        uint32_t size = 0;
        float minimumLog2 = 0.0f;
        float maximumLog2 = 0.0f;
        std::vector<float> rgba32f;
        std::vector<uint16_t> rgba16f;

        [[nodiscard]] bool halfPrecision() const noexcept { return !rgba16f.empty(); }
        // The same texels read as a 2D tile row (size^2 x size): the pre-C3 layout.
        [[nodiscard]] uint32_t width() const noexcept { return size * size; }
        [[nodiscard]] uint32_t height() const noexcept { return size; }
        [[nodiscard]] size_t nodeCount() const noexcept {
            return static_cast<size_t>(size) * size * size;
        }
        // The shaper's log2 span, as the output pass and the CPU twin compute it
        // (float): log2(2^max + 2^min) - min. 26 exactly for the pinned [-10, 16].
        [[nodiscard]] float logRange() const noexcept;
    };

    [[nodiscard]] AcesOutputLut loadAcesOutputLut(
        const std::filesystem::path& path);
    [[nodiscard]] std::array<float, 3> sampleAcesOutputLutEncoded(
        const AcesOutputLut& lut, std::array<float, 3> sceneAcesCg) noexcept;

} // namespace Iridium::Color
