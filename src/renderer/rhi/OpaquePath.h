#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Iridium {

    // M7.11: how standard opaque surfaces reach the canonical surface cache.
    //   Auto       - Visibility when the device supports it, else GBuffer
    //                (the default since M7.11f).
    //   GBuffer    - the raster evaluates materials and writes the G-buffer
    //                (the fallback).
    //   Visibility - the raster writes depth and the visibility payload; a
    //                full-screen resolve evaluates materials once per pixel
    //                and writes the same G-buffer (ADR-0006, production since
    //                M7.11f). Requested explicitly, an unsupported device fails.
    enum class OpaquePath : uint8_t {
        GBuffer,
        Visibility,
        Auto,
    };

    [[nodiscard]] constexpr std::string_view opaquePathName(OpaquePath path) noexcept {
        switch (path) {
        case OpaquePath::GBuffer: return "gbuffer";
        case OpaquePath::Visibility: return "visibility";
        case OpaquePath::Auto: return "auto";
        }
        return "unknown";
    }

    [[nodiscard]] constexpr std::optional<OpaquePath> parseOpaquePath(
        std::string_view value) noexcept {
        if (value == "gbuffer") return OpaquePath::GBuffer;
        if (value == "visibility") return OpaquePath::Visibility;
        if (value == "auto") return OpaquePath::Auto;
        return std::nullopt;
    }

} // namespace Iridium
