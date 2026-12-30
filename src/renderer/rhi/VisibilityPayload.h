#pragma once

#include <array>
#include <cstdint>

namespace Iridium {

    // M7.11: the visibility payload, an R32G32B32A32_UINT texel per pixel
    // written by the visibility raster (indexed today, M8 mesh shaders later):
    //   x   = the dense instantiated-primitive index (ADR-0014 primitive record,
    //         bits 0-29), whether yzw name cluster vertices (bit 30, M8b.3) and
    //         whether the triangle faced the camera (bit 31, as the rasterizer
    //         decided it with the material's cull state);
    //   yzw = the triangle's three vertices. Indexed draws: their indices as
    //         the draw delivered them (base vertex included) in the
    //         primitive's vertex stream, which every LOD of it shares
    //         (M7.11d). Cluster draws: the 32-bit word each vertex starts at
    //         in the primitive's cluster data (GeometryClusterVertex).
    // x == VisibilityPayloadEmpty marks a pixel with no opaque surface (the
    // clear value is all ones in every word). It carries no shading values.
    // assets/shaders/include/visibility_payload.glsl mirrors this.
    inline constexpr uint32_t VisibilityPayloadEmpty = 0xFFFFFFFFu;
    inline constexpr uint32_t VisibilityPayloadFrontFacing = 0x80000000u;
    inline constexpr uint32_t VisibilityPayloadClusterVertices = 0x40000000u;
    // Dense primitive indices stay at or below this.
    inline constexpr uint32_t VisibilityPayloadMaxPrimitive = 0x3FFFFFFEu;

    struct VisibilityPayload {
        uint32_t primitiveFacing = VisibilityPayloadEmpty;
        std::array<uint32_t, 3> vertices{ VisibilityPayloadEmpty,
            VisibilityPayloadEmpty, VisibilityPayloadEmpty };

        [[nodiscard]] constexpr bool empty() const noexcept {
            return primitiveFacing == VisibilityPayloadEmpty;
        }
        [[nodiscard]] constexpr uint32_t primitive() const noexcept {
            return primitiveFacing &
                ~(VisibilityPayloadFrontFacing | VisibilityPayloadClusterVertices);
        }
        [[nodiscard]] constexpr bool frontFacing() const noexcept {
            return (primitiveFacing & VisibilityPayloadFrontFacing) != 0u;
        }
    };

    // The caller keeps primitive at most VisibilityPayloadMaxPrimitive.
    [[nodiscard]] constexpr VisibilityPayload packVisibilityPayload(
        uint32_t primitive, bool frontFacing,
        std::array<uint32_t, 3> vertices) noexcept {
        return { primitive | (frontFacing ? VisibilityPayloadFrontFacing : 0u), vertices };
    }

    static_assert(sizeof(VisibilityPayload) == 16);
    static_assert(packVisibilityPayload(VisibilityPayloadMaxPrimitive, true, { 1u, 2u, 3u })
        .primitive() == VisibilityPayloadMaxPrimitive);
    static_assert(packVisibilityPayload(VisibilityPayloadMaxPrimitive, true, { 1u, 2u, 3u })
        .frontFacing());
    static_assert(!packVisibilityPayload(VisibilityPayloadMaxPrimitive, true, { 0u, 0u, 0u })
        .empty());
    static_assert(!packVisibilityPayload(0u, false, { 0u, 0u, 0u }).empty());
    static_assert(VisibilityPayload{}.empty());

} // namespace Iridium
