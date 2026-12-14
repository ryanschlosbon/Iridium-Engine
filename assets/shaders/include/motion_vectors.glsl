#ifndef IRIDIUM_MOTION_VECTORS_GLSL
#define IRIDIUM_MOTION_VECTORS_GLSL

// M9.1 per-pixel motion. velocity = current UV - previous UV, both from
// unjittered projections (current: ubo.proj * ubo.view; previous: the view's
// previous-turn view-projection), so a consumer finds the previous position
// at uv - velocity. A surface point that was behind the previous camera has
// no valid previous position: it reports IridiumMotionNoHistory, which lies
// far off screen, so temporal consumers reject it.
// Requires include/view_uniforms.glsl. The velocity derives only from the
// current/previous world positions, so indexed, visibility-resolve and
// mesh-shader emitters produce identical vectors (ADR-0006).

const float IridiumMotionNoHistory = 4.0;

#if defined(IRIDIUM_MOTION_VERTEX)
layout(location = 6) out vec4 fragMotionCurrentClip;
layout(location = 7) out vec4 fragMotionPreviousClip;

void iridiumEmitMotion(vec4 worldPosition, vec4 previousWorldPosition) {
    fragMotionCurrentClip = ubo.proj * ubo.view * worldPosition;
    fragMotionPreviousClip = ubo.previousViewProjection * previousWorldPosition;
}
#endif

// The velocity of a surface point from its current (unjittered) and previous
// clip positions; the visibility resolve (M7.11b) reconstructs both.
vec2 iridiumMotionVectorFromClips(vec4 currentClip, vec4 previousClip) {
    if (currentClip.w <= 0.0 || previousClip.w <= 0.0)
        return vec2(IridiumMotionNoHistory);
    vec2 current = currentClip.xy / currentClip.w;
    vec2 previous = previousClip.xy / previousClip.w;
    return (current - previous) * 0.5;
}

#if defined(IRIDIUM_MOTION_FRAGMENT)
layout(location = 6) in vec4 fragMotionCurrentClip;
layout(location = 7) in vec4 fragMotionPreviousClip;

vec2 iridiumMotionVector() {
    return iridiumMotionVectorFromClips(fragMotionCurrentClip, fragMotionPreviousClip);
}
#endif

#endif
