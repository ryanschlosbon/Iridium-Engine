#ifndef IRIDIUM_VISIBILITY_PAYLOAD_GLSL
#define IRIDIUM_VISIBILITY_PAYLOAD_GLSL

// M7.11d: the visibility payload (src/renderer/rhi/VisibilityPayload.h), an
// R32G32B32A32_UINT texel:
//   x   = dense instantiated-primitive index (bits 0-29) | cluster vertices
//         (bit 30) | front facing (bit 31);
//   yzw = the triangle's three vertices. Indexed draws: their indices as the
//         draw delivered them (base vertex included), in the primitive's
//         vertex stream. Cluster draws (bit 30, M8b.3): the word each starts
//         at in the primitive's cluster data (include/vgeo_vertex.glsl).
// x == IRIDIUM_VISIBILITY_EMPTY marks a pixel with no opaque surface.
#define IRIDIUM_VISIBILITY_EMPTY 0xFFFFFFFFu
#define IRIDIUM_VISIBILITY_FRONT_FACING 0x80000000u
#define IRIDIUM_VISIBILITY_CLUSTER_VERTICES 0x40000000u

uvec4 iridiumPackVisibility(uint primitive, bool frontFacing, uvec3 vertices) {
    return uvec4(primitive | (frontFacing ? IRIDIUM_VISIBILITY_FRONT_FACING : 0u),
        vertices);
}

bool iridiumVisibilityEmpty(uvec4 payload) {
    return payload.x == IRIDIUM_VISIBILITY_EMPTY;
}

uint iridiumVisibilityPrimitive(uvec4 payload) {
    // M8b.7 PROTOTYPE: a cluster draw's bits 25-29 carry a diced triangle.
    uint mask = (payload.x & IRIDIUM_VISIBILITY_CLUSTER_VERTICES) != 0u
        ? 0x01ffffffu : 0x3fffffffu;
    return payload.x & mask;
}

bool iridiumVisibilityClusterVertices(uvec4 payload) {
    return (payload.x & IRIDIUM_VISIBILITY_CLUSTER_VERTICES) != 0u;
}

bool iridiumVisibilityFrontFacing(uvec4 payload) {
    return (payload.x & IRIDIUM_VISIBILITY_FRONT_FACING) != 0u;
}

uvec3 iridiumVisibilityVertices(uvec4 payload) {
    return payload.yzw;
}

#endif
