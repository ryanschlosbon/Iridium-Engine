#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Iridium {

    // M7.11: how standard opaque surfaces reach the canonical surface cache.
    //   GBuffer    - the raster evaluates materials and writes the G-buffer
    //                (production default; the fallback).
    //   Visibility - the raster writes depth and the visibility payload; a
    //                full-screen resolve evaluates materials once per pixel
    //                and writes the same G-buffer (ADR-0006 experiment).
    enum class OpaquePath : uint8_t {
        GBuffer,
        Visibility,
    };

    [[nodiscard]] constexpr std::string_view opaquePathName(OpaquePath path) noexcept {
        switch (path) {
        case OpaquePath::GBuffer: return "gbuffer";
        case OpaquePath::Visibility: return "visibility";
        }
        return "unknown";
    }

    [[nodiscard]] constexpr std::optional<OpaquePath> parseOpaquePath(
        std::string_view value) noexcept {
        if (value == "gbuffer") return OpaquePath::GBuffer;
        if (value == "visibility") return OpaquePath::Visibility;
        return std::nullopt;
    }

} // namespace Iridium
