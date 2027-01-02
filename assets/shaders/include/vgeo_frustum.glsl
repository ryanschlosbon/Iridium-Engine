#ifndef IRIDIUM_VGEO_FRUSTUM_GLSL
#define IRIDIUM_VGEO_FRUSTUM_GLSL

// The main view's frustum test, shared by the cluster tests
// (vgeo_cluster_test.glsl) and the whole-instance test (vgeo_seed.comp).
// Include view_uniforms.glsl first.

bool vgeoOrthographic() {
    return ubo.proj[2][3] == 0.0;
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

#endif
