#ifndef IRIDIUM_SHADOW_VISIBILITY_GLSL
#define IRIDIUM_SHADOW_VISIBILITY_GLSL

// M7.8.3 / ADR-0022 section 7: the one entry point for a light's shadow visibility.
// Deferred lighting, forward and complex-forward materials, transparency and probe
// capture all call iridiumShadowVisibility; none of them picks a shadow technique
// itself. Include after directional_shadow.glsl, spot_shadow.glsl and
// point_shadow.glsl (IRIDIUM_LIGHTING_SET names the shared scene set).
//
// The virtual shadow bindings (32 to 35 of that set) are declared here for every
// consumer, so a consumer that samples pages needs nothing else.

#define VSM_SAMPLE_SET IRIDIUM_LIGHTING_SET
#define VSM_SAMPLE_BINDING_POOL 32
#define VSM_SAMPLE_BINDING_FRAME 33
#define VSM_SAMPLE_BINDING_SLOTS 34
#define VSM_SAMPLE_BINDING_TABLE 35
#include "include/vsm_sample.glsl"

// The virtual representation's directional filter (ADR-0022 section 7, candidate
// (a): the conventional filter carried onto pages). The receiver is moved along its
// geometric normal and biased in texels of the level sampled; a blocker search
// gives the penumbra radius from the source's angular size; the filter blends
// bilinearly reconstructed comparisons. Up to two texels of penumbra the taps are a
// fixed pattern (no noise); above, a disk whose rotation is hashed from the shadow
// texel, so the pattern stays on the surface. Returns -1 when no resident page
// covers the receiver.
const float IridiumVirtualNormalOffsetTexels = 0.5;
const float IridiumVirtualReceiverBiasTexels = 1.25;
const float IridiumVirtualPlaneClampTexels = 2.0;

float iridiumVirtualDirectionalVisibility(IridiumShadowReceiver receiver, vec3 surfaceToLight) {
    float footprint = distance(receiver.worldPosition, vsmSampleFrame.cameraPosition.xyz) *
        vsmSampleFrame.pixelAngle;
    VsmSamplePage page = vsmSampleDirectionalPage(receiver.worldPosition, footprint);
    if (!page.mapped) return -1.0;
    float texelWorld = page.worldUnitsPerTexel;
    vec3 world = receiver.worldPosition + receiver.geometricNormal * texelWorld *
        iridiumShadowNormalOffsetScale(receiver.geometricNormal, surfaceToLight,
            IridiumVirtualNormalOffsetTexels);
    vec2 cell;
    float depth;
    vsmSampleLevelCell(page.level, world, cell, depth);
    float texelDepth = texelWorld * page.depthPerMeter;   // depth per texel of distance
    float noL = clamp(dot(receiver.shadingNormal, surfaceToLight), 0.0, 1.0);
    float reference = depth - IridiumVirtualReceiverBiasTexels * texelDepth *
        mix(1.0, 2.0, 1.0 - noL);

    // Receiver-plane depth gradient, in depth per texel of tap offset.
    mat4 worldToClip = vsmSampleLevelMatrix(page.level);
    vec4 clipDx = worldToClip * vec4(receiver.worldPositionDx, 0.0);
    vec4 clipDy = worldToClip * vec4(receiver.worldPositionDy, 0.0);
    float texelsPerClip = 0.5 * float(VsmSamplePagesPerAxis * VsmSamplePageTexels);
    vec2 gradient = iridiumShadowReceiverPlaneGradient(clipDx.xy * texelsPerClip,
        clipDy.xy * texelsPerClip, clipDx.z, clipDy.z);
    float planeClamp = IridiumVirtualPlaneClampTexels * texelDepth;
    float cellPerTexel = 1.0 / float(VsmSamplePageTexels);

    float tanRadius = vsmSampleFrame.directionalFilter.x;
    uint filterTaps = uint(vsmSampleFrame.directionalFilter.y);
    uint blockerTaps = uint(vsmSampleFrame.directionalFilter.z);
    float maximumRadius = vsmSampleFrame.directionalFilter.w;
    float penumbra = 0.0;
    float rotation = iridiumShadowRotation(cell * float(VsmSamplePageTexels));
    if (blockerTaps != 0u && tanRadius > 0.0) {
        // The search covers the widest penumbra the profile allows (a blocker may
        // be anywhere up the light), never less than the filter's own reach.
        float searchRadius = iridiumShadowSearchRadius(maximumRadius, maximumRadius);
        float blockerDepth = 0.0;
        float blockers = 0.0;
        for (uint tap = 0u; tap < 32u; ++tap) {
            if (tap >= blockerTaps) break;
            vec2 offset = iridiumShadowDiskSample(tap, blockerTaps, rotation) * searchRadius;
            float stored = vsmSampleTapDepth(page.level, cell + offset * cellPerTexel);
            // Against the receiver's plane itself, not the clamped correction the
            // filter taps use: under a low sun the plane's depth changes by more
            // than the clamp per texel, and the receiver's own surface would count
            // as a blocker at the search's far taps, collapsing the penumbra.
            float tapReference = reference + dot(gradient, offset);
            if (stored < tapReference) {
                blockerDepth += stored;
                blockers += 1.0;
            }
        }
        if (blockers == 0.0) return 1.0;
        penumbra = clamp((reference - blockerDepth / blockers) / page.depthPerMeter *
            tanRadius / texelWorld, 0.0, maximumRadius);
    }
    if (penumbra < IRIDIUM_SHADOW_SMOOTH_LIMIT) {
        // Four bilinear comparisons around the receiver: a fixed, smooth footprint.
        float reach = 0.5 * max(1.0, penumbra);
        float visibility = 0.0;
        for (uint tap = 0u; tap < 4u; ++tap) {
            vec2 offset = vec2((tap & 1u) != 0u ? reach : -reach,
                (tap & 2u) != 0u ? reach : -reach);
            visibility += vsmSampleTapVisibility(page.level, cell + offset * cellPerTexel,
                reference + clamp(dot(gradient, offset), -planeClamp * length(offset),
                    planeClamp * length(offset)));
        }
        return visibility * 0.25;
    }
    float visibility = 0.0;
    uint taps = max(filterTaps, 1u);
    for (uint tap = 0u; tap < 64u; ++tap) {
        if (tap >= taps) break;
        vec2 offset = iridiumShadowDiskSample(tap, taps, rotation) * penumbra;
        visibility += vsmSampleTapVisibility(page.level, cell + offset * cellPerTexel,
            reference + clamp(dot(gradient, offset), -planeClamp * length(offset),
                planeClamp * length(offset)));
    }
    return visibility / float(min(taps, 64u));
}

// Visibility of light `lightSlot` at the receiver: 1 lit, 0 shadowed.
// `surfaceToLight` is the unit direction to the light, `viewDepth` the receiver's
// distance along the view (cascade selection).
float iridiumShadowVisibility(uint lightSlot, PackedGpuLight lightRecord,
    IridiumShadowReceiver receiver, vec3 surfaceToLight, float viewDepth) {
    float visibility;
    if (vsmSampleFrame.directionalLightSlot == lightSlot + 1u) {
        // The virtual representation owns this light (the conventional cascades
        // are not drawn for it). A receiver no resident page covers takes the
        // light's budget fallback, which is "unshadowed" until contact shadows
        // exist (M7.8.6).
        visibility = iridiumVirtualDirectionalVisibility(receiver, surfaceToLight);
        if (visibility < 0.0) visibility = 1.0;
    } else {
        visibility = iridiumDirectionalShadowVisibility(lightSlot, receiver,
            surfaceToLight, viewDepth);
    }
    uint lightType = floatBitsToUint(lightRecord.shapeMetadata.z) & 3u;
    if (lightType == IRIDIUM_LIGHT_TYPE_SPOT)
        visibility *= iridiumSpotShadowVisibility(lightSlot, lightRecord, receiver,
            surfaceToLight);
    else if (lightType == IRIDIUM_LIGHT_TYPE_POINT)
        visibility *= iridiumPointShadowVisibility(lightSlot, lightRecord, receiver,
            surfaceToLight);
    return visibility;
}

#endif
