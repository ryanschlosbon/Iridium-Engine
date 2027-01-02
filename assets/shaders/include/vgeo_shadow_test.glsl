#ifndef IRIDIUM_VGEO_SHADOW_TEST_GLSL
#define IRIDIUM_VGEO_SHADOW_TEST_GLSL

// M8b.1: the view-generic caster tests, shared by the hierarchy traversal
// (vgeo_shadow_seed.comp, vgeo_shadow_traverse.comp) and the reference
// selection that tests every cluster (vgeo_shadow_select.comp), so both select
// the same clusters. Requires gpu_scene_records.glsl, vgeo_common.glsl with
// VGEO_SHADOW_PARAMETERS, and the counters (VGEO_SHADOW_COUNTERS).
//
// A view is any light-space or capture view (VgeoShadowView). The cut is the
// main view's, measured in the view's texels: for an orthographic view a
// simplification of `error` world units is error / worldUnitsPerTexel texels
// wherever it is; for a perspective view it follows the distance to the
// group's sphere.

VGEO_SHADOW_VIEWS;
layout(std430, set = 5, binding = 2) writeonly buffer VgeoVisible {
    uvec2 values[];
} vgeoVisible;

#ifdef VGEO_SHADOW_VIRTUAL
// M7.8.2d / ADR-0022 section 5: virtual shadow pages. Set 3 is the virtual shadow
// state (include/vsm_common.glsl); the map says which pages are drawn this frame.
#define VSM_SET 3
#define VSM_TABLE_ACCESS readonly
#include "include/vsm_common.glsl"
#include "include/vsm_raster_map.glsl"
layout(std430, set = 3, binding = 12) readonly buffer VsmRasterMap {
    uint words[];
} vsmRasterMap;

// The world pages of the view's level a bound touches (inclusive), from its clip
// centre and radius; false when it is outside the level's window.
bool vgeoVirtualPageRect(VgeoShadowView view, vec4 clip, vec2 clipRadius,
        out ivec2 low, out ivec2 high) {
    ivec2 lowCell = max(ivec2(floor(((clip.xy - clipRadius) * 0.5 + 0.5) * 128.0)), ivec2(0));
    ivec2 highCell = min(ivec2(floor(((clip.xy + clipRadius) * 0.5 + 0.5) * 128.0)),
        ivec2(127));
    if (any(greaterThan(lowCell, highCell))) return false;
    ivec2 origin = vsmSlots.slots[view.pageSlot].originPage;
    low = origin + lowCell;
    high = origin + highCell;
    return true;
}

// True when no page drawn this frame can hold anything inside the bound. Small
// bounds read the page cells, larger ones the 8 x 8 blocks; a bound over more than
// sixteen blocks is kept (conservative).
bool vgeoVirtualNoPage(VgeoShadowView view, vec4 clip, vec2 clipRadius) {
    ivec2 low, high;
    if (!vgeoVirtualPageRect(view, clip, clipRadius, low, high)) return true;
    uint level = view.pageSlot - vsmFrame.directionalFirstSlot;
    ivec2 size = high - low + 1;
    if (size.x * size.y <= 16) {
        for (int y = low.y; y <= high.y; ++y)
            for (int x = low.x; x <= high.x; ++x)
                if (vsmRasterMap.words[vsmRasterMapCell(level, ivec2(x, y))] != 0u) return false;
        return true;
    }
    ivec2 blockLow = low >> 3;
    ivec2 blockHigh = high >> 3;
    ivec2 blocks = blockHigh - blockLow + 1;
    if (blocks.x * blocks.y > 16) return false;
    for (int y = blockLow.y; y <= blockHigh.y; ++y)
        for (int x = blockLow.x; x <= blockHigh.x; ++x)
            if (vsmRasterMap.words[vsmRasterMapBlock(level, ivec2(x, y))] != 0u) return false;
    return true;
}
#endif

vec3 vgeoShadowPoint(GpuSceneTransform transform, vec3 point) {
    return vec3(dot(transform.row0.xyz, point) + transform.row0.w,
        dot(transform.row1.xyz, point) + transform.row1.w,
        dot(transform.row2.xyz, point) + transform.row2.w);
}

// Largest axis scale of the instance (columns of the 3x3 part).
float vgeoShadowScale(GpuSceneTransform transform) {
    return sqrt(max(max(
        transform.row0.x * transform.row0.x + transform.row1.x * transform.row1.x +
            transform.row2.x * transform.row2.x,
        transform.row0.y * transform.row0.y + transform.row1.y * transform.row1.y +
            transform.row2.y * transform.row2.y),
        transform.row0.z * transform.row0.z + transform.row1.z * transform.row1.z +
            transform.row2.z * transform.row2.z));
}

// A mirrored instance reverses every triangle's winding: its one-sided
// casters are drawn two-sided (never fewer faces than the material asks for).
bool vgeoShadowMirrored(GpuSceneTransform transform) {
    vec3 column0 = vec3(transform.row0.x, transform.row1.x, transform.row2.x);
    vec3 column1 = vec3(transform.row0.y, transform.row1.y, transform.row2.y);
    vec3 column2 = vec3(transform.row0.z, transform.row1.z, transform.row2.z);
    return dot(cross(column0, column1), column2) < 0.0;
}

// Texels of error a simplification of `error` (object units) makes in the view.
float vgeoShadowTexels(VgeoShadowView view, vec4 sphere, float error,
        GpuSceneTransform transform, float scale) {
    if (view.worldUnitsPerTexel > 0.0)
        return error * (scale / view.worldUnitsPerTexel);
    vec3 centre = vgeoShadowPoint(transform, sphere.xyz);
    return error * (scale * view.viewPositionScale.w) / max(
        length(centre - view.viewPositionScale.xyz) - sphere.w * scale, 1.0e-3);
}

// True when nothing inside the world-space sphere can be drawn by the view:
// it is wholly outside one side of the view's clip rectangle, behind a
// perspective view, or outside the depth range (which the raster clips). The
// clip-space radius is the world radius times each clip row's scale, so the
// test is conservative, and a sphere inside a rejected sphere is rejected too.
bool vgeoShadowOutside(VgeoShadowView view, vec3 centre, float radius,
        out vec4 clip, out vec2 clipRadius) {
    clip = view.worldToClip * vec4(centre, 1.0);
    clipRadius = radius * vec2(
        length(vec3(view.worldToClip[0][0], view.worldToClip[1][0], view.worldToClip[2][0])),
        length(vec3(view.worldToClip[0][1], view.worldToClip[1][1], view.worldToClip[2][1])));
    float depthRadius = radius * length(vec3(view.worldToClip[0][2],
        view.worldToClip[1][2], view.worldToClip[2][2]));
    float wRadius = radius * length(vec3(view.worldToClip[0][3],
        view.worldToClip[1][3], view.worldToClip[2][3]));
    if (clip.w + wRadius <= 0.0) return true;
    vec2 low = view.clipRect.xy;
    vec2 high = view.clipRect.zw;
    if (any(greaterThan(clip.xy - high * clip.w, clipRadius + abs(high) * wRadius)))
        return true;
    if (any(greaterThan(low * clip.w - clip.xy, clipRadius + abs(low) * wRadius)))
        return true;
    if (clip.z - depthRadius > clip.w + wRadius || clip.z + depthRadius < 0.0)
        return true;
#ifdef VGEO_SHADOW_VIRTUAL
    if ((view.flags & VgeoShadowViewPages) != 0u && vgeoVirtualNoPage(view, clip, clipRadius))
        return true;
#endif
    return false;
}

void vgeoShadowTestCluster(uint viewIndex, VgeoShadowView view, uint itemIndex,
        VgeoItem item, uint cluster, GpuSceneTransform transform, float scale,
        bool mirrored) {
    if (!vgeoClusterResident(item, cluster)) return;
    VgeoCluster record = vgeoReadCluster(item, cluster);
    atomicAdd(vgeoCounters.values[VgeoShadowTestedWord], 1u);

    float refinedTexels = vgeoShadowTexels(view, record.refinedSphere,
        record.refinedError, transform, scale);
    float parentTexels = vgeoShadowTexels(view, record.parentSphere,
        record.parentError, transform, scale);
    if (!(parentTexels > view.errorTexels)) return;
    // As the main view's test: a resident finer page replaces this cluster,
    // an absent one is requested and this cluster stands in.
    bool finerWanted = refinedTexels > view.errorTexels;
    bool finerMissing = finerWanted && !vgeoRefinedAvailable(item, record.refinedPage);
    if (finerWanted && !finerMissing) {
        vgeoRequestPage(item, vgeoClusterPage(item, cluster), refinedTexels);
        return;
    }

    vec3 centre = vgeoShadowPoint(transform, record.boundsSphere.xyz);
    float radius = record.boundsSphere.w * scale;
    vec4 clip;
    vec2 clipRadius;
    if (vgeoShadowOutside(view, centre, radius, clip, clipRadius)) return;
    vgeoRequestPage(item, vgeoClusterPage(item, cluster), parentTexels);
    if (finerMissing) vgeoRequestCasterPage(item, record.refinedPage, refinedTexels);

    // Back faces: a one-sided cluster whose every triangle faces away from
    // the view draws nothing. As the main view's test (vgeo_cluster_test.glsl):
    // only under a rotation with uniform, unmirrored scale.
    if ((view.flags & VgeoShadowViewConeCull) != 0u && (item.classIndex & 2u) == 0u &&
            !mirrored && record.coneAxisCutoff.w < 1.0) {
        vec3 column0 = vec3(transform.row0.x, transform.row1.x, transform.row2.x);
        vec3 column1 = vec3(transform.row0.y, transform.row1.y, transform.row2.y);
        vec3 column2 = vec3(transform.row0.z, transform.row1.z, transform.row2.z);
        vec3 lengths = vec3(length(column0), length(column1), length(column2));
        float largest = max(lengths.x, max(lengths.y, lengths.z));
        float smallest = min(lengths.x, min(lengths.y, lengths.z));
        if (largest - smallest <= 1.0e-4 * largest && smallest > 0.0) {
            vec3 axis = -(column0 * record.coneAxisCutoff.x +
                column1 * record.coneAxisCutoff.y +
                column2 * record.coneAxisCutoff.z) / largest;
            bool away;
            if (view.worldUnitsPerTexel > 0.0) {
                // Orthographic: one view direction, that of increasing depth.
                vec3 direction = normalize(vec3(view.worldToClip[0][2],
                    view.worldToClip[1][2], view.worldToClip[2][2]));
                away = dot(direction, axis) >= record.coneAxisCutoff.w;
            } else {
                vec3 toCluster = centre - view.viewPositionScale.xyz;
                away = dot(toCluster, axis) >=
                    record.coneAxisCutoff.w * length(toCluster) + radius;
            }
            if (away) {
                atomicAdd(vgeoCounters.values[VgeoShadowBackfaceWord], 1u);
                return;
            }
        }
    }
    atomicAdd(vgeoCounters.values[VgeoShadowSelectedWord], 1u);

#ifdef VGEO_SHADOW_VIRTUAL
    if ((view.flags & VgeoShadowViewPages) != 0u) {
        // One entry per drawn page the cluster touches, into the class lists all
        // levels share: x is the caster in the low 16 bits and the physical page
        // above, y the cluster. A cluster over more than 8 x 8 pages (it should be
        // tens of texels across at its level) keeps the first 64 and is counted.
        ivec2 low, high;
        if (!vgeoVirtualPageRect(view, clip, clipRadius, low, high)) return;
        if (any(greaterThan(high - low, ivec2(7)))) {
            atomicAdd(vgeoCounters.values[VgeoShadowOversizeWord], 1u);
            high = min(high, low + ivec2(7));
        }
        uint level = view.pageSlot - vsmFrame.directionalFirstSlot;
        uint classList = item.classIndex | (mirrored ? 2u : 0u);
        for (int y = low.y; y <= high.y; ++y) {
            for (int x = low.x; x <= high.x; ++x) {
                uint mapped = vsmRasterMap.words[vsmRasterMapCell(level, ivec2(x, y))];
                if (mapped == 0u) continue;
                uint entry = atomicAdd(vgeoCounters.values[vgeoShadowVisibleWord(classList)], 1u);
                if (entry >= vgeoShadow.capacity) {
                    atomicAdd(vgeoCounters.values[vgeoShadowOverflowWord(classList)], 1u);
                    continue;
                }
                vgeoVisible.values[classList * vgeoShadow.capacity + entry] =
                    uvec2(itemIndex | ((mapped - 1u) << 16u), cluster);
            }
        }
        return;
    }
#endif
    uint listBase = viewIndex * VgeoShadowViewLists;
    // M8.7 candidate: an opaque cluster of small triangles, small in the view
    // and wholly inside its depth range (orthographic views only), goes to the
    // compute rasterizer; a full software list leaves it on the mesh path.
    if (view.softwareResolution != 0u && (item.classIndex & 1u) == 0u &&
            view.worldUnitsPerTexel > 0.0) {
        float diameter = max(clipRadius.x, clipRadius.y) * float(view.softwareResolution);
        float depthRadius = radius * length(vec3(view.worldToClip[0][2],
            view.worldToClip[1][2], view.worldToClip[2][2]));
        if (clip.z - depthRadius > 0.0 && clip.z + depthRadius < 1.0 &&
                diameter <= VgeoShadowSoftwareMaxDiameter &&
                diameter <= view.softwareTexels *
                    sqrt(float(max(record.triangleCount, 1u)))) {
            uint softwareList = listBase + VgeoShadowSoftwareClass;
            uint softwareSlot = atomicAdd(
                vgeoCounters.values[vgeoShadowVisibleWord(softwareList)], 1u);
            if (softwareSlot < min(vgeoShadow.capacity, VgeoShadowSoftwareLimit)) {
                vgeoVisible.values[softwareList * vgeoShadow.capacity + softwareSlot] =
                    uvec2(itemIndex, cluster);
                return;
            }
        }
    }
    uint list = listBase + (item.classIndex | (mirrored ? 2u : 0u));
    uint slot = atomicAdd(vgeoCounters.values[vgeoShadowVisibleWord(list)], 1u);
    if (slot >= vgeoShadow.capacity) {
        atomicAdd(vgeoCounters.values[vgeoShadowOverflowWord(list)], 1u);
        return;
    }
    vgeoVisible.values[list * vgeoShadow.capacity + slot] = uvec2(itemIndex, cluster);
}

#endif
