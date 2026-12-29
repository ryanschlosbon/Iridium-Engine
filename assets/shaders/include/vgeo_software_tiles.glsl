#ifndef IRIDIUM_VGEO_SOFTWARE_TILES_GLSL
#define IRIDIUM_VGEO_SOFTWARE_TILES_GLSL

// M8 gate 4: the compute rasterizers mark the 64-pixel tiles they may have
// written, one bit a tile in words that follow the per-pixel (or per-texel)
// words of the same buffer; the merge draws one quad per marked tile. The
// feature zeroes the tile words before each rasterizer dispatch.
const uint VgeoSoftwareTileShift = 6u;

// Tiles along an axis of `size` pixels.
uint vgeoSoftwareTiles(uint size) {
    return (size + (1u << VgeoSoftwareTileShift) - 1u) >> VgeoSoftwareTileShift;
}

// Corner `vertex` (0-5: two triangles wound like the full-screen triangle) of
// the tile at pixel `origin`, in normalized device coordinates.
vec2 vgeoSoftwareTileCorner(uvec2 origin, uint vertex, uvec2 extent) {
    uvec2 corner = uvec2(vertex == 1u || vertex == 3u || vertex == 4u ? 1u : 0u,
        vertex == 2u || vertex == 4u || vertex == 5u ? 1u : 0u);
    uvec2 pixel = min(origin + (corner << VgeoSoftwareTileShift), extent);
    return vec2(pixel) / vec2(extent) * 2.0 - 1.0;
}

#endif
