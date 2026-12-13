#pragma once

#include <cstdint>

namespace Iridium {

    // M7.11: the visibility payload, an R32G32_UINT texel per pixel written by
    // the visibility raster (indexed today, M8 mesh shaders later):
    //   x = the dense instantiated-primitive index (ADR-0014 primitive record);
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

    struct VisibilityPayload {
        uint32_t primitive = VisibilityPayloadEmpty;
        uint32_t lodTriangle = VisibilityPayloadEmpty;

        [[nodiscard]] constexpr bool empty() const noexcept {
            return primitive == VisibilityPayloadEmpty;
        }
        [[nodiscard]] constexpr uint32_t triangle() const noexcept {
            return lodTriangle & VisibilityPayloadTriangleMask;
        }
        [[nodiscard]] constexpr uint32_t lodOrdinal() const noexcept {
            return lodTriangle >> VisibilityPayloadTriangleBits;
        }
    };

    // The caller keeps primitive below VisibilityPayloadEmpty, lodOrdinal at
    // most 15 and triangle within 28 bits.
    [[nodiscard]] constexpr VisibilityPayload packVisibilityPayload(
        uint32_t primitive, uint32_t lodOrdinal, uint32_t triangle) noexcept {
        return { primitive, (lodOrdinal << VisibilityPayloadTriangleBits) |
            (triangle & VisibilityPayloadTriangleMask) };
    }

    static_assert(sizeof(VisibilityPayload) == 8);
    static_assert(packVisibilityPayload(7u, 3u, 0x0ABCDEFu).triangle() == 0x0ABCDEFu);
    static_assert(packVisibilityPayload(7u, 15u, VisibilityPayloadTriangleMask)
        .lodOrdinal() == 15u);
    static_assert(!packVisibilityPayload(0u, 0u, 0u).empty());
    static_assert(VisibilityPayload{}.empty());

} // namespace Iridium
