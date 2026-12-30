// The sphere-against-depth-pyramid test shared by the cluster path
// (vgeo_cluster_test.glsl, vgeo_reselect.comp) and the indexed culler
// (M8.5b: gpu_scene_frustum_compact.comp, gpu_scene_late_occlusion.comp).
#ifndef IRIDIUM_VGEO_OCCLUSION_GLSL
#define IRIDIUM_VGEO_OCCLUSION_GLSL

// True when a world-space sphere is behind everything the pyramid recorded.
// Conservative: any doubt (near-plane crossing, orthographic view, off-screen)
// answers false. `projection` supplies the depth mapping and focal scales;
// `viewProjection` is the matrix the pyramid's depth was rendered with.
bool vgeoOccluded(sampler2D pyramid, mat4 viewProjection, mat4 projection,
        vec3 centre, float radius) {
    if (projection[2][3] == 0.0) return false;
    vec4 clip = viewProjection * vec4(centre, 1.0);
    float nearestW = clip.w - radius;
    if (nearestW <= 1.0e-3) return false;
    vec2 ndc = clip.xy / clip.w;
    vec2 halfExtent = radius * (abs(vec2(projection[0][0], projection[1][1])) + abs(ndc)) /
        nearestW;
    vec2 lowUv = clamp((ndc - halfExtent) * 0.5 + 0.5, vec2(0.0), vec2(1.0));
    vec2 highUv = clamp((ndc + halfExtent) * 0.5 + 0.5, vec2(0.0), vec2(1.0));
    if (any(greaterThanEqual(lowUv, highUv))) return false;
    vec2 size = vec2(textureSize(pyramid, 0));
    vec2 texels = (highUv - lowUv) * size;
    float mip = ceil(log2(max(max(texels.x, texels.y), 1.0)));
    mip = min(mip, float(textureQueryLevels(pyramid) - 1));
    // At this mip the rectangle spans at most two texels each way.
    float farthest = max(
        max(textureLod(pyramid, lowUv, mip).r, textureLod(pyramid, highUv, mip).r),
        max(textureLod(pyramid, vec2(lowUv.x, highUv.y), mip).r,
            textureLod(pyramid, vec2(highUv.x, lowUv.y), mip).r));
    // ndc z of a point at clip w: z = P22 / P23 + P32 / w (clip.w = P23 * view z).
    float nearestDepth = projection[2][2] / projection[2][3] +
        projection[3][2] / nearestW;
    return nearestDepth > farthest;
}

#endif
