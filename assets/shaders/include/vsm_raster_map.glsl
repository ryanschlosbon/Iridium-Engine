#ifndef IRIDIUM_VSM_RASTER_MAP_GLSL
#define IRIDIUM_VSM_RASTER_MAP_GLSL

// M7.8.2d: addressing of the per-frame map of drawn pages (vsm_raster_map.comp).
// `cell` is a world page coordinate of the level; `block` is a world page
// coordinate shifted right by three. Both are addressed toroidally.

const uint VsmRasterMapLevels = 16u;
const uint VsmRasterMapCells = 128u * 128u;
const uint VsmRasterMapBlocks = 16u * 16u;

uint vsmRasterMapCell(uint level, ivec2 cell) {
    uvec2 wrapped = uvec2(cell) & 127u;
    return level * VsmRasterMapCells + wrapped.y * 128u + wrapped.x;
}
uint vsmRasterMapBlock(uint level, ivec2 block) {
    uvec2 wrapped = uvec2(block) & 15u;
    return VsmRasterMapLevels * VsmRasterMapCells + level * VsmRasterMapBlocks +
        wrapped.y * 16u + wrapped.x;
}

#endif
