#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace Iridium::Color {

    // A size^3 output LUT over the log2-offset shaper [2^minimumLog2, 2^maximumLog2],
    // stored as the 2D atlas the output pass samples (output.frag lutTexel): the
    // z-slice of node (x, y, z) is a size x size tile, x across and y down, at tile
    // (z % columns, z / columns). Up to 128^3 the tiles form one row, so node
    // (x, y, z) is texel ((y * size + z) * size + x), the pinned file's order.
    // Nodes are RGBA32F (`rgba32f`) or, for engine-generated LUTs, RGBA16F half
    // bits (`rgba16f`, M9c C3); exactly one of the two is filled.
    struct AcesOutputLut {
        // The widest atlas row: the pre-C3 128^3 table's width.
        static constexpr uint32_t MaxAtlasWidth = 16384;

        // Tiles per atlas row: size / the fewest rows that keep a row within
        // MaxAtlasWidth (128 -> 128, 192 -> 64; 1 when only one-tile rows fit).
        [[nodiscard]] static constexpr uint32_t atlasColumns(uint32_t size) noexcept {
            for (uint32_t rows = 1; rows < size; ++rows)
                if (size % rows == 0 &&
                    static_cast<uint64_t>(size / rows) * size <= MaxAtlasWidth)
                    return size / rows;
            return 1;
        }
        // Node (x, y, z)'s texel index in an atlas of `columns` tiles per row.
        [[nodiscard]] static constexpr size_t texelIndex(uint32_t size,
            uint32_t columns, uint32_t x, uint32_t y, uint32_t z) noexcept {
            const size_t u = static_cast<size_t>(z % columns) * size + x;
            const size_t v = static_cast<size_t>(z / columns) * size + y;
            return v * columns * size + u;
        }

        uint32_t size = 0;
        float minimumLog2 = 0.0f;
        float maximumLog2 = 0.0f;
        std::vector<float> rgba32f;
        std::vector<uint16_t> rgba16f;

        [[nodiscard]] bool halfPrecision() const noexcept { return !rgba16f.empty(); }
        [[nodiscard]] uint32_t tileColumns() const noexcept { return atlasColumns(size); }
        [[nodiscard]] uint32_t width() const noexcept { return tileColumns() * size; }
        [[nodiscard]] uint32_t height() const noexcept {
            return size / tileColumns() * size;
        }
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
