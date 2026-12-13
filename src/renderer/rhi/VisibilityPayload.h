#pragma once

#include <cstdint>

namespace Iridium {

    // M7.11: the visibility payload, an R32G32_UINT texel per pixel written by
    // the visibility raster (indexed today, M8 mesh shaders later):
    //   x = the dense instantiated-primitive index (ADR-0014 primitive record,
    //       bits 0-30) and whether the triangle faced the camera (bit 31, as
    //       the rasterizer decided it with the material's cull state);
    //   y = the selected LOD ordinal (bits 28-31) and the triangle index within
    //       that LOD's geometry (bits 0-27).
    // x == VisibilityPayloadEmpty marks a pixel with no opaque surface (the
    // clear value is all ones in both words). It carries no shading values.
    // assets/shaders/include/visibility_payload.glsl mirrors this.
    inline constexpr uint32_t VisibilityPayloadEmpty = 0xFFFFFFFFu;
    inline constexpr uint32_t VisibilityPayloadTriangleBits = 28u;
    inline constexpr uint32_t VisibilityPayloadTriangleMask =
        (1u << VisibilityPayloadTriangleBits) - 1u;
    inline constexpr uint32_t VisibilityPayloadMaxLodOrdinal = 15u;
    inline constexpr uint32_t VisibilityPayloadFrontFacing = 0x80000000u;
    // Dense primitive indices stay below this (the empty value excluded).
    inline constexpr uint32_t VisibilityPayloadMaxPrimitive = 0x7FFFFFFEu;

    struct VisibilityPayload {
        uint32_t primitiveFacing = VisibilityPayloadEmpty;
        uint32_t lodTriangle = VisibilityPayloadEmpty;

        [[nodiscard]] constexpr bool empty() const noexcept {
            return primitiveFacing == VisibilityPayloadEmpty;
        }
        [[nodiscard]] constexpr uint32_t primitive() const noexcept {
            return primitiveFacing & ~VisibilityPayloadFrontFacing;
        }
        [[nodiscard]] constexpr bool frontFacing() const noexcept {
            return (primitiveFacing & VisibilityPayloadFrontFacing) != 0u;
        }
        [[nodiscard]] constexpr uint32_t triangle() const noexcept {
            return lodTriangle & VisibilityPayloadTriangleMask;
        }
        [[nodiscard]] constexpr uint32_t lodOrdinal() const noexcept {
            return lodTriangle >> VisibilityPayloadTriangleBits;
        }
    };

    // The caller keeps primitive at most VisibilityPayloadMaxPrimitive,
    // lodOrdinal at most 15 and triangle within 28 bits.
    [[nodiscard]] constexpr VisibilityPayload packVisibilityPayload(
        uint32_t primitive, bool frontFacing, uint32_t lodOrdinal,
        uint32_t triangle) noexcept {
        return { primitive | (frontFacing ? VisibilityPayloadFrontFacing : 0u),
            (lodOrdinal << VisibilityPayloadTriangleBits) |
                (triangle & VisibilityPayloadTriangleMask) };
    }

    static_assert(sizeof(VisibilityPayload) == 8);
    static_assert(packVisibilityPayload(7u, true, 3u, 0x0ABCDEFu).triangle() == 0x0ABCDEFu);
    static_assert(packVisibilityPayload(7u, false, 15u, VisibilityPayloadTriangleMask)
        .lodOrdinal() == 15u);
    static_assert(packVisibilityPayload(VisibilityPayloadMaxPrimitive, true, 0u, 0u)
        .primitive() == VisibilityPayloadMaxPrimitive);
    static_assert(packVisibilityPayload(VisibilityPayloadMaxPrimitive, true, 0u, 0u)
        .frontFacing());
    static_assert(!packVisibilityPayload(VisibilityPayloadMaxPrimitive, true, 15u,
        VisibilityPayloadTriangleMask).empty());
    static_assert(!packVisibilityPayload(0u, false, 0u, 0u).empty());
    static_assert(VisibilityPayload{}.empty());

} // namespace Iridium
