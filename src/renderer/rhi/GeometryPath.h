#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Iridium {

    // M8: how opaque and alpha-masked geometry is submitted to the visibility
    // raster.
    //   Auto        - Virtualized where the device and the opaque path support
    //                 it, otherwise Indexed (the default; owner, M8 gate 4,
    //                 2026-12-29).
    //   Indexed     - whole primitives through indexed indirect draws with
    //                 discrete LODs (the fallback and the comparator).
    //   Virtualized - primitives cooked with a cluster DAG are drawn as GPU
    //                 selected clusters through mesh shaders; everything else
    //                 stays indexed. Needs the visibility opaque path and
    //                 VK_EXT_mesh_shader; requested on an unsupported device,
    //                 start-up fails.
    // Both write the same visibility payload.
    enum class GeometryPath : uint8_t {
        Auto,
        Indexed,
        Virtualized,
    };

    [[nodiscard]] constexpr std::string_view geometryPathName(GeometryPath path) noexcept {
        switch (path) {
        case GeometryPath::Auto: return "auto";
        case GeometryPath::Indexed: return "indexed";
        case GeometryPath::Virtualized: return "virtualized";
        }
        return "unknown";
    }

    [[nodiscard]] constexpr std::optional<GeometryPath> parseGeometryPath(
        std::string_view value) noexcept {
        if (value == "auto") return GeometryPath::Auto;
        if (value == "indexed") return GeometryPath::Indexed;
        if (value == "virtualized") return GeometryPath::Virtualized;
        return std::nullopt;
    }

} // namespace Iridium
