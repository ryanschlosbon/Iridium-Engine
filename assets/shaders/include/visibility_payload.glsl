#ifndef IRIDIUM_VISIBILITY_PAYLOAD_GLSL
#define IRIDIUM_VISIBILITY_PAYLOAD_GLSL

// M7.11: the visibility payload (src/renderer/rhi/VisibilityPayload.h).
//   x = dense instantiated-primitive index (bits 0-30) | front facing (bit 31);
//   y = selected LOD ordinal (bits 28-31) | triangle within that geometry (0-27).
// x == IRIDIUM_VISIBILITY_EMPTY marks a pixel with no opaque surface.
#define IRIDIUM_VISIBILITY_EMPTY 0xFFFFFFFFu
#define IRIDIUM_VISIBILITY_TRIANGLE_BITS 28u
#define IRIDIUM_VISIBILITY_TRIANGLE_MASK 0x0FFFFFFFu
#define IRIDIUM_VISIBILITY_FRONT_FACING 0x80000000u

uvec2 iridiumPackVisibility(uint primitive, bool frontFacing, uint lodOrdinal,
    uint triangle) {
    return uvec2(primitive | (frontFacing ? IRIDIUM_VISIBILITY_FRONT_FACING : 0u),
        (lodOrdinal << IRIDIUM_VISIBILITY_TRIANGLE_BITS) |
        (triangle & IRIDIUM_VISIBILITY_TRIANGLE_MASK));
}

bool iridiumVisibilityEmpty(uvec2 payload) {
    return payload.x == IRIDIUM_VISIBILITY_EMPTY;
}

uint iridiumVisibilityPrimitive(uvec2 payload) {
    return payload.x & ~IRIDIUM_VISIBILITY_FRONT_FACING;
}

bool iridiumVisibilityFrontFacing(uvec2 payload) {
    return (payload.x & IRIDIUM_VISIBILITY_FRONT_FACING) != 0u;
}

uint iridiumVisibilityTriangle(uvec2 payload) {
    return payload.y & IRIDIUM_VISIBILITY_TRIANGLE_MASK;
}

uint iridiumVisibilityLodOrdinal(uvec2 payload) {
    return payload.y >> IRIDIUM_VISIBILITY_TRIANGLE_BITS;
}

#endif
