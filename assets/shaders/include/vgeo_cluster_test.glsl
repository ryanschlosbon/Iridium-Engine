#ifndef IRIDIUM_VGEO_CLUSTER_TEST_GLSL
#define IRIDIUM_VGEO_CLUSTER_TEST_GLSL

// M8.3/M8.4: the per-cluster test of the first selection pass, shared by the
// brute-force pass (vgeo_select.comp) and the hierarchy traversal
// (vgeo_traverse.comp), so both select exactly the same clusters. Requires
// view_uniforms.glsl, gpu_scene_records.glsl, vgeo_common.glsl, the counters
// (VGEO_COUNTERS) and bindings 2, 3 and 4 declared below.
//
// The cut: a cluster is drawn when its own group's simplified error projects
// above the pixel threshold and the group it was simplified from projects at
// or below it. All clusters of a group share those two values, so
// neighbouring clusters always agree and the surface has no cracks. M8b.4: a
// cluster whose finer group's page is not resident is drawn in its place.

layout(set = 5, binding = 3) uniform sampler2D vgeoPyramid;
layout(std430, set = 5, binding = 4) writeonly buffer VgeoRetest {
    uvec2 values[];
} vgeoRetest;
VGEO_MARKS;
#include "vgeo_software.glsl"

vec3 vgeoTransformPoint(GpuSceneTransform transform, vec3 point) {
    return vec3(dot(transform.row0.xyz, point) + transform.row0.w,
        dot(transform.row1.xyz, point) + transform.row1.w,
        dot(transform.row2.xyz, point) + transform.row2.w);
}

// Largest axis scale of the instance (columns of the 3x3 part).
float vgeoTransformScale(GpuSceneTransform transform) {
    return sqrt(max(max(
        transform.row0.x * transform.row0.x + transform.row1.x * transform.row1.x +
            transform.row2.x * transform.row2.x,
        transform.row0.y * transform.row0.y + transform.row1.y * transform.row1.y +
            transform.row2.y * transform.row2.y),
        transform.row0.z * transform.row0.z + transform.row1.z * transform.row1.z +
            transform.row2.z * transform.row2.z));
}

// M8b.5: an orthographic main view (no perspective divide: clip w is 1).
bool vgeoOrthographic() {
    return ubo.proj[2][3] == 0.0;
}

// Pixels of error a simplification of `error` (object units) makes at the
// distance of its sphere. Orthographic: the same at every distance.
float vgeoProjectedError(vec4 sphere, float error, GpuSceneTransform transform,
        float scale) {
    if (vgeoOrthographic())
        return error * scale * (0.5 * abs(ubo.proj[1][1]) * vgeo.viewportHeight);
    vec3 centre = vgeoTransformPoint(transform, sphere.xyz);
    float distance = max(length(centre - ubo.cameraPosition.xyz) - sphere.w * scale,
        1.0e-3);
    return error * scale / distance * (0.5 * abs(ubo.proj[1][1]) * vgeo.viewportHeight);
}

// Frustum: true when the world-space sphere is wholly outside one of the four
// side planes or behind the near plane, in clip space (unjittered projection).
// Exact plane distances, so a sphere inside a rejected sphere is rejected too
// (the traversal culls a node's subtree by the node's culling sphere).
bool vgeoOutsideFrustum(vec3 centre, float radius, out vec4 clip) {
    clip = ubo.proj * ubo.view * vec4(centre, 1.0);
    if (vgeoOrthographic()) {
        // Parallel side planes; the depth range is left to the rasterizer.
        return abs(clip.x) - clip.w > radius * abs(ubo.proj[0][0]) ||
            abs(clip.y) - clip.w > radius * abs(ubo.proj[1][1]);
    }
    float sideX = radius * sqrt(ubo.proj[0][0] * ubo.proj[0][0] + 1.0);
    float sideY = radius * sqrt(ubo.proj[1][1] * ubo.proj[1][1] + 1.0);
    return clip.w + radius <= 0.0 || abs(clip.x) - clip.w > sideX ||
        abs(clip.y) - clip.w > sideY;
}

void vgeoTestCluster(uint itemIndex, VgeoItem item, uint cluster,
        GpuSceneInstance instance, GpuSceneTransform transform, float scale) {
    if (!vgeoClusterResident(item, cluster)) return;
    VgeoCluster record = vgeoReadCluster(item, cluster);
    atomicAdd(vgeoCounters.testedClusters, 1u);

    // Level of detail first: most clusters of a deep hierarchy fail it.
    float refined = vgeoProjectedError(record.refinedSphere, record.refinedError,
        transform, scale);
    float parent = vgeoProjectedError(record.parentSphere, record.parentError,
        transform, scale);
    if (!(parent > vgeo.errorPixels)) return;
    // A finer group is wanted. When its page is resident this cluster is not
    // drawn (it still marks its own page as in use: a page under use by its
    // finer pages must not be evicted first); when it is absent this cluster
    // stands in and the page is requested below.
    bool finerWanted = refined > vgeo.errorPixels;
    bool finerMissing = finerWanted && !vgeoRefinedAvailable(item, record.refinedPage);
    if (finerWanted && !finerMissing) {
        vgeoRequestPage(item, vgeoClusterPage(item, cluster), refined);
        return;
    }

    // Frustum: the bounding sphere against the four side planes and the near
    // plane.
    vec3 centre = vgeoTransformPoint(transform, record.boundsSphere.xyz);
    float radius = record.boundsSphere.w * scale;
    vec4 clip;
    if (vgeoOutsideFrustum(centre, radius, clip)) return;
    vgeoRequestPage(item, vgeoClusterPage(item, cluster), parent);
    if (finerMissing) vgeoRequestPage(item, record.refinedPage, refined);

    // Back faces: when every triangle of a one-sided cluster faces away from
    // the camera nothing of it can be drawn. The cone is in object space, so
    // this is used only under a rotation with uniform, unmirrored scale;
    // anything else keeps the cluster.
    if ((vgeo.occlusion & 4u) != 0u && (item.classIndex & 2u) == 0u &&
            record.coneAxisCutoff.w < 1.0) {
        vec3 column0 = vec3(transform.row0.x, transform.row1.x, transform.row2.x);
        vec3 column1 = vec3(transform.row0.y, transform.row1.y, transform.row2.y);
        vec3 column2 = vec3(transform.row0.z, transform.row1.z, transform.row2.z);
        vec3 lengths = vec3(length(column0), length(column1), length(column2));
        float largest = max(lengths.x, max(lengths.y, lengths.z));
        float smallest = min(lengths.x, min(lengths.y, lengths.z));
        if (largest - smallest <= 1.0e-4 * largest && smallest > 0.0 &&
                dot(cross(column0, column1), column2) > 0.0) {
            // The engine's front faces are the reverse of the winding the
            // cone was computed for, so the axis is negated.
            vec3 axis = -(column0 * record.coneAxisCutoff.x +
                column1 * record.coneAxisCutoff.y +
                column2 * record.coneAxisCutoff.z) / largest;
            // Orthographic: every ray has the view's direction (the radius
            // term accounts for a perspective view's rays fanning out).
            bool orthographic = vgeoOrthographic();
            vec3 toCluster = orthographic ? -ubo.inverseView[2].xyz
                : centre - ubo.cameraPosition.xyz;
            if (dot(toCluster, axis) >= record.coneAxisCutoff.w * length(toCluster) +
                    (orthographic ? 0.0 : radius)) {
                atomicAdd(vgeoCounters.backfaceClusters, 1u);
                return;
            }
        }
    }
    atomicAdd(vgeoCounters.selectedClusters, 1u);

    // Occlusion against last frame's pyramid, where the cluster was last
    // frame (the instance's previous transform, the previous view). A cluster
    // hidden then is not drawn now but retested against this frame's depth,
    // so nothing that became visible is lost.
    if ((vgeo.occlusion & 3u) == 3u) {
        GpuSceneTransform previous = transforms.values[instance.references.y];
        if (vgeoOccluded(vgeoPyramid, ubo.previousViewProjection, ubo.proj,
                vgeoTransformPoint(previous, record.boundsSphere.xyz), radius)) {
            uint retest = atomicAdd(vgeoCounters.retestCount, 1u);
            if (retest < vgeo.capacity) vgeoRetest.values[retest] = uvec2(itemIndex, cluster);
            return;
        }
    }

    // Chosen: one mark, in the software plane for small-triangle clusters
    // (M8.6). "vgeo.compact" writes the lists from the marks in a fixed order.
    if (vgeoSoftwareRoute(item.classIndex, record.triangleCount, clip, radius, ubo.proj)) {
        VGEO_MARK(1u, item, cluster);
    } else {
        VGEO_MARK(0u, item, cluster);
    }
}

#endif
