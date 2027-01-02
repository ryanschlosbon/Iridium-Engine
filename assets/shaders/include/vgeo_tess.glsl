#ifndef IRIDIUM_VGEO_TESS_GLSL
#define IRIDIUM_VGEO_TESS_GLSL

// M8b.7 PROTOTYPE (branch m8b7-displacement-prototype, not for main): every
// cluster triangle is diced 4 x 4 into sixteen micro-triangles whose vertices
// move along the interpolated normal by a procedural height. The raster
// (vgeo_raster.mesh) and the resolve (visibility_resolve.frag) both rebuild a
// micro-triangle from the base triangle's three vertices and its index, so the
// payload still names stored vertices only. Include after IridiumVertex.

const uint VgeoTessFactor = 4u;
const uint VgeoTessTriangles = 16u;
// fragPrimitive / payload.x bits of a diced cluster draw.
const uint VgeoTessBit = 1u << 25u;
const uint VgeoTessIndexShift = 26u;
const uint VgeoTessPrimitiveMask = 0x01ffffffu;

// The displacement amount in metres (view uniforms: half millimetres).
float vgeoTessAmount(uint renderInfoW) {
    return float((renderInfoW >> 16u) & 0xffu) * 0.0005;
}

float vgeoTessHash(vec2 cell) {
    uvec2 q = uvec2(ivec2(cell));
    uint h = q.x * 0x27d4eb2fu ^ q.y * 0x165667b1u;
    h ^= h >> 15u; h *= 0x2c1b3c6du;
    h ^= h >> 12u; h *= 0x297a2d39u;
    h ^= h >> 15u;
    return float(h) / 4294967296.0;
}
float vgeoTessNoise(vec2 p) {
    vec2 cell = floor(p);
    vec2 t = p - cell;
    t = t * t * (3.0 - 2.0 * t);
    return mix(mix(vgeoTessHash(cell), vgeoTessHash(cell + vec2(1.0, 0.0)), t.x),
        mix(vgeoTessHash(cell + vec2(0.0, 1.0)), vgeoTessHash(cell + vec2(1.0, 1.0)), t.x), t.y);
}
// Height in [0, 1] at a texture coordinate (the wall fixture's are in metres):
// pits 2.5 cm and 1 cm across.
float vgeoTessHeight(vec2 uv) {
    return 0.6 * vgeoTessNoise(uv * 40.0) + 0.4 * vgeoTessNoise(uv * 95.0 + 17.0);
}

// The three lattice corners (i, j), i + j <= 4, of micro-triangle `index`, in
// the base triangle's winding.
void vgeoTessCorners(uint index, out ivec2 a, out ivec2 b, out ivec2 c) {
    if (index < 10u) {
        int i = int(index);
        int j = 0;
        for (int length = 4; i >= length; --length) { i -= length; ++j; }
        a = ivec2(i, j); b = ivec2(i + 1, j); c = ivec2(i, j + 1);
    } else {
        int i = int(index) - 10;
        int j = 0;
        for (int length = 3; i >= length; --length) { i -= length; ++j; }
        a = ivec2(i + 1, j); b = ivec2(i + 1, j + 1); c = ivec2(i, j + 1);
    }
}

IridiumVertex vgeoTessVertex(IridiumVertex v0, IridiumVertex v1, IridiumVertex v2,
        ivec2 corner, float amount) {
    vec3 w = vec3(float(4 - corner.x - corner.y), float(corner.x), float(corner.y)) * 0.25;
    IridiumVertex result;
    precise vec3 position = w.x * v0.position + w.y * v1.position + w.z * v2.position;
    precise vec3 normal = w.x * v0.normal + w.y * v1.normal + w.z * v2.normal;
    precise vec2 uv0 = w.x * v0.uv0 + w.y * v1.uv0 + w.z * v2.uv0;
    result.normal = normalize(normal);
    result.uv0 = uv0;
    result.uv1 = w.x * v0.uv1 + w.y * v1.uv1 + w.z * v2.uv1;
    result.color = w.x * v0.color + w.y * v1.color + w.z * v2.color;
    result.tangent = vec4(w.x * v0.tangent.xyz + w.y * v1.tangent.xyz + w.z * v2.tangent.xyz,
        v0.tangent.w);
    result.position = position + result.normal * (vgeoTessHeight(uv0) * amount);
    return result;
}

#endif
