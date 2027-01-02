#ifndef IRIDIUM_VGEO_DEBUG_GLSL
#define IRIDIUM_VGEO_DEBUG_GLSL

// M8b.4: finds the cluster a resolved cluster triangle belongs to, for the
// --geometry-debug views, from what the visibility payload already carries: a
// vertex's word in the primitive's page base. Mirrors GeometryClusters.h.
// Include vgeo_vertex.glsl first. Debug only: a few dozen dependent loads.

const uint VgeoPoolMagic = 0x4c504756u;
const uint VgeoPoolSlotWords = (256u << 10u) / 4u;
const uint VgeoDebugRecordWords = 24u;

struct VgeoDebugCluster {
    bool found;
    bool root;      // in the primitive's root page
    uint page;
    uint cluster;
    uint level;
};

VgeoDebugCluster vgeoDebugFindCluster(VgeoWords words, uint vertexWord) {
    VgeoDebugCluster result;
    result.found = false;
    result.root = false;
    result.page = 0u;
    result.cluster = 0u;
    result.level = 0u;
    uint pageWord = 0u;
    uint first = 0u;
    uint count = 0u;
    if (words.values[0] == VgeoPoolMagic) {
        // The page pool: its directory names the page.
        uint slotCount = words.values[1];
        uint slotStart = words.values[2] * 4u;
        uint rootBase = 4u + slotCount * 4u;
        uint low = 0u;
        uint high = words.values[3];
        for (uint step = 0u; step < 32u && low < high; ++step) {
            uint middle = (low + high) >> 1u;
            if (words.values[rootBase + middle * 4u] * 4u <= vertexWord) low = middle + 1u;
            else high = middle;
        }
        if (low > 0u && vertexWord < words.values[rootBase + (low - 1u) * 4u + 1u] * 4u) {
            uint entry = rootBase + (low - 1u) * 4u;
            pageWord = words.values[entry] * 4u;
            count = words.values[entry + 2u];
            result.root = true;
        } else {
            if (vertexWord < slotStart) return result;
            uint slot = (vertexWord - slotStart) / VgeoPoolSlotWords;
            if (slot >= slotCount) return result;
            uint entry = 4u + slot * 4u;
            result.page = words.values[entry];
            count = words.values[entry + 1u];
            first = words.values[entry + 2u];
            pageWord = slotStart + slot * VgeoPoolSlotWords;
        }
    } else {
        // The primitive's own cluster data: its page table, in page order.
        uint clusterCount = words.values[0];
        if (clusterCount == 0u) return result;
        uint table = words.values[1] >> 2u;
        uint pageCount = words.values[(words.values[2] >> 2u) + clusterCount - 1u] + 1u;
        uint low = 0u;
        uint high = pageCount;
        for (uint step = 0u; step < 32u && low < high; ++step) {
            uint middle = (low + high) >> 1u;
            uint offset = words.values[table + middle * 4u];
            if (offset != 0u && offset * 4u <= vertexWord) low = middle + 1u;
            else high = middle;
        }
        if (low == 0u) return result;
        result.page = low - 1u;
        result.root = result.page == 0u;
        pageWord = words.values[table + result.page * 4u] * 4u;
        first = words.values[table + result.page * 4u + 1u];
        count = (low < pageCount ? words.values[table + low * 4u + 1u] : clusterCount) - first;
    }
    // The page's records, in the order of their vertices.
    uint low = 0u;
    uint high = count;
    for (uint step = 0u; step < 32u && low < high; ++step) {
        uint middle = (low + high) >> 1u;
        if (pageWord + words.values[pageWord + middle * VgeoDebugRecordWords + 18u] <=
                vertexWord) {
            low = middle + 1u;
        } else {
            high = middle;
        }
    }
    if (low == 0u) return result;
    result.cluster = first + low - 1u;
    result.level = words.values[pageWord + (low - 1u) * VgeoDebugRecordWords + 21u];
    result.found = true;
    return result;
}

vec3 vgeoDebugHashColour(uint value) {
    uint hash = value * 0x9e3779b1u;
    hash ^= hash >> 15u;
    hash *= 0x2c1b3c6du;
    hash ^= hash >> 12u;
    return 0.15 + 0.75 * vec3(float(hash & 0xffu), float((hash >> 8u) & 0xffu),
        float((hash >> 16u) & 0xffu)) / 255.0;
}

// Level 0 (original geometry) green, through yellow and red to violet.
vec3 vgeoDebugLevelColour(uint level) {
    float t = clamp(float(level) / 12.0, 0.0, 1.0);
    vec3 a = vec3(0.10, 0.75, 0.20);
    vec3 b = vec3(0.90, 0.80, 0.10);
    vec3 c = vec3(0.90, 0.15, 0.10);
    vec3 d = vec3(0.45, 0.15, 0.85);
    return t < 1.0 / 3.0 ? mix(a, b, t * 3.0)
        : t < 2.0 / 3.0 ? mix(b, c, t * 3.0 - 1.0) : mix(c, d, t * 3.0 - 2.0);
}

#endif
