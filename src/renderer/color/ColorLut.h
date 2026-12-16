#pragma once

// M9c C5c: authored 3D look LUTs (.cube). A look LUT is a creative grade authored in
// a scene-referred log space: Iridium applies it ACEScct in, ACEScct out (Resolve's
// "Export LUT" from an ACEScct timeline), inside a grade, so it holds on SDR and HDR
// and under every output operator. Display-referred LUTs (Rec.709 in and out, or
// camera-log -> Rec.709 conversions) are not looks and do not belong here.
//
// Every LUT is held as a uniform 3D grid evaluated by tetrahedral interpolation.
// .cube files: Adobe Cube LUT Specification 1.0 (LUT_3D_SIZE, LUT_1D_SIZE,
// DOMAIN_MIN / DOMAIN_MAX, TITLE, # comments) and Resolve's 1D-shaper + 3D form
// (LUT_1D_INPUT_RANGE / LUT_3D_INPUT_RANGE). A plain 3D LUT up to MaxStoredSize is
// kept exactly; a 1D, shaper or larger LUT is evaluated onto a ResampledSize grid.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace Iridium::Color {

    struct ColorLut {
        static constexpr uint32_t MaxStoredSize = 128;   // the GPU atlas: size^2 wide
        static constexpr uint32_t ResampledSize = 65;

        uint32_t size = 0;                 // nodes per axis (size^3 nodes)
        glm::vec3 domainMin{ 0.0f };
        glm::vec3 domainMax{ 1.0f };
        std::vector<glm::vec3> nodes;      // red fastest, then green, then blue

        [[nodiscard]] bool valid() const noexcept;
        [[nodiscard]] const glm::vec3& node(uint32_t r, uint32_t g, uint32_t b) const noexcept {
            return nodes[(static_cast<size_t>(b) * size + g) * size + r];
        }
        // Tetrahedral interpolation; the input is clamped to the domain.
        [[nodiscard]] glm::vec3 sample(glm::vec3 value) const noexcept;
    };

    struct CubeLutParseResult {
        std::optional<ColorLut> lut;
        std::string title;
        std::string error;      // the first problem, with its line number
        bool resampled = false; // the file was a 1D, shaper or oversized LUT
    };

    [[nodiscard]] CubeLutParseResult parseCubeLut(std::string_view text);

} // namespace Iridium::Color
