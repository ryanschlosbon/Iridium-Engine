#ifndef IRIDIUM_VSM_CASTERS_GLSL
#define IRIDIUM_VSM_CASTERS_GLSL

// M7.8.2: indexed casters of the dirty pages (ADR-0022 section 5). One indexed
// indirect command is written per (caster, dirty page it overlaps); its
// firstInstance indexes a record {primitive, physical page} the vertex stage reads.
// Each draw bin (geometry buffers x pipeline variant) owns a fixed range of
// `binCapacity` commands starting at bin x binCapacity.
//
// The caster counts buffer (words):
//   [0, dirtyCapacity x VsmCasterBinLimit)   commands per (dirty page, bin)
//   then VsmCasterBinLimit words              write cursor per bin
//   then VsmCasterBinLimit words              draw count per bin (indirect count)
//   then dirtyCapacity words                  triangles per dirty page, in units of 64
//                                             (so a page of huge meshes cannot wrap)

const uint VsmCasterBinLimit = 32u;

struct VsmCasterParameters {
    uint candidateCount;
    uint binCount;
    uint binCapacity;       // commands per bin
    uint dirtyCapacity;     // dirty pages the counts cover
    uint dirty;             // first word of the dirty list in the work buffer
    float lodErrorTexels;
    uint transformCount;
    uint instanceCount;
    uint primitiveCount;
    uint geometryCount;
    uint mode;
    uint triangleBudget;    // triangles drawn into pages per frame
};

uint vsmCasterCursorWord(uint dirtyCapacity, uint bin) {
    return dirtyCapacity * VsmCasterBinLimit + bin;
}
uint vsmCasterDrawCountWord(uint dirtyCapacity, uint bin) {
    return dirtyCapacity * VsmCasterBinLimit + VsmCasterBinLimit + bin;
}

uint vsmCasterTriangleWord(uint dirtyCapacity, uint page) {
    return dirtyCapacity * VsmCasterBinLimit + 2u * VsmCasterBinLimit + page;
}

// The cell coordinate of a clip-space point in a page: [0, 1]^2 across the page.
vec2 vsmPageCell(VsmSlot slot, VsmPageRecord page, vec2 clipXY) {
    return (clipXY * 0.5 + 0.5) * float(VsmPagesPerAxis) -
        vec2(ivec2(page.pageX, page.pageY) - slot.originPage);
}

#endif
