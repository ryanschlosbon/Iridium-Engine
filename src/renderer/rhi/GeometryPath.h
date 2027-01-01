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

    // M8b.6: the largest page pool, in MiB. Above 4 GiB some primitives draw
    // and cast wrongly (measured: Intel Sponza identical to resident at 4096,
    // wrong at 4200 and every larger size); consistent with a 32-bit byte
    // offset where the shaders index the pool, not yet isolated. Lifting the
    // limit needs page-relative addressing in the cluster shaders.
    inline constexpr uint32_t GeometryClusterPoolMaximumMiB = 4096;

    // --geometry-debug: what the visibility resolve colours opaque surfaces by.
    //   Triangles - each triangle (both geometry paths).
    //   Clusters, Levels, Pages (M8b.4) - cluster draws by their cluster, by
    //     their level in the DAG (0 is the original geometry), or by the page
    //     that holds them (root pages grey); indexed draws stay neutral. Found
    //     from the resolved triangle's vertices, so the payload is unchanged.
    // The values are the view uniforms' field (ViewTransportGeometryDebugShift).
    enum class GeometryDebugView : uint8_t {
        Off = 0,
        Triangles = 1,
        Clusters = 2,
        Levels = 3,
        Pages = 4,
    };

    [[nodiscard]] constexpr std::optional<GeometryDebugView> parseGeometryDebugView(
        std::string_view value) noexcept {
        if (value == "off") return GeometryDebugView::Off;
        if (value == "triangles") return GeometryDebugView::Triangles;
        if (value == "clusters") return GeometryDebugView::Clusters;
        if (value == "levels") return GeometryDebugView::Levels;
        if (value == "pages") return GeometryDebugView::Pages;
        return std::nullopt;
    }

} // namespace Iridium
