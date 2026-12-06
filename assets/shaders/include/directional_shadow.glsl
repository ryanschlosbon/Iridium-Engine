#ifndef IRIDIUM_DIRECTIONAL_SHADOW_GLSL
#define IRIDIUM_DIRECTIONAL_SHADOW_GLSL

#include "include/shadow_filter.glsl"

#ifndef IRIDIUM_LIGHTING_SET
#error IRIDIUM_LIGHTING_SET must name the shared scene descriptor set
#endif

layout(set = IRIDIUM_LIGHTING_SET, binding = 20)
    uniform sampler2DArray iridiumDirectionalShadowMap;
layout(std140, set = IRIDIUM_LIGHTING_SET, binding = 21) uniform
    IridiumDirectionalShadowData {
    mat4 iridiumWorldToShadowClip[8];
    vec4 iridiumShadowSplitFar[2];
    uvec4 iridiumShadowMetadata[2];
    vec4 iridiumShadowTexelWorldSize[2];
    vec4 iridiumShadowDepthSpanMeters[2];
    vec4 iridiumShadowFilterParameters[2];
    uvec4 iridiumShadowFilterMetadata[2];
    vec4 iridiumShadowBiasParameters;
};

float iridiumDirectionalShadowBilinearCompare(uint layer, vec2 uv,
    vec2 receiverUv, float referenceDepth, vec2 depthGradient,
    float correctionPerTexel) {
    ivec2 size = textureSize(iridiumDirectionalShadowMap, 0).xy;
    vec2 pixel = uv * vec2(size) - vec2(0.5);
    ivec2 base = ivec2(floor(pixel));
    vec2 blend = fract(pixel);
    ivec2 maximumPixel = size - ivec2(1);
    ivec2 p00 = clamp(base, ivec2(0), maximumPixel);
    ivec2 p10 = clamp(base + ivec2(1, 0), ivec2(0), maximumPixel);
    ivec2 p01 = clamp(base + ivec2(0, 1), ivec2(0), maximumPixel);
    ivec2 p11 = clamp(base + ivec2(1, 1), ivec2(0), maximumPixel);
    vec2 inverseSize = 1.0 / vec2(size);
    vec2 offset00 = (vec2(p00) + vec2(0.5)) * inverseSize - receiverUv;
    vec2 offset10 = (vec2(p10) + vec2(0.5)) * inverseSize - receiverUv;
    vec2 offset01 = (vec2(p01) + vec2(0.5)) * inverseSize - receiverUv;
    vec2 offset11 = (vec2(p11) + vec2(0.5)) * inverseSize - receiverUv;
    vec2 texels = vec2(size);
    float v00 = iridiumShadowCompare(iridiumShadowReceiverPlaneReferenceAt(
        referenceDepth, depthGradient, offset00, correctionPerTexel,
        length(offset00 * texels)), texelFetch(
        iridiumDirectionalShadowMap, ivec3(p00, int(layer)), 0).r);
    float v10 = iridiumShadowCompare(iridiumShadowReceiverPlaneReferenceAt(
        referenceDepth, depthGradient, offset10, correctionPerTexel,
        length(offset10 * texels)), texelFetch(
        iridiumDirectionalShadowMap, ivec3(p10, int(layer)), 0).r);
    float v01 = iridiumShadowCompare(iridiumShadowReceiverPlaneReferenceAt(
        referenceDepth, depthGradient, offset01, correctionPerTexel,
        length(offset01 * texels)), texelFetch(
        iridiumDirectionalShadowMap, ivec3(p01, int(layer)), 0).r);
    float v11 = iridiumShadowCompare(iridiumShadowReceiverPlaneReferenceAt(
        referenceDepth, depthGradient, offset11, correctionPerTexel,
        length(offset11 * texels)), texelFetch(
        iridiumDirectionalShadowMap, ivec3(p11, int(layer)), 0).r);
    return mix(mix(v00, v10, blend.x), mix(v01, v11, blend.x), blend.y);
}

// Deterministic B-spline-weighted comparisons over every texel in the kernel's
// footprint (scale <= ~1.94 texels keeps it within 8x8 texels: 16 gathers).
// Each texel is compared against the receiver plane at its own centre. Texels
// outside the map read the opaque-white border, which is unoccluded.
float iridiumDirectionalShadowSmoothFilter(uint layer, vec2 uv, float scale,
    float referenceDepth, vec2 depthGradient, float correctionPerTexel) {
    vec2 size = vec2(textureSize(iridiumDirectionalShadowMap, 0).xy);
    vec2 inverseSize = 1.0 / size;
    vec2 position = uv * size - vec2(0.5); // texel-centre coordinates
    float support = 2.0 * scale;
    ivec2 first = ivec2(floor(position - support)) + ivec2(1);
    ivec2 last = ivec2(ceil(position + support)) - ivec2(1);
    float inverseScale = 1.0 / scale;
    float visibility = 0.0;
    float totalWeight = 0.0;
    for (int y = first.y; y <= last.y; y += 2) {
        for (int x = first.x; x <= last.x; x += 2) {
            // Gathered at the shared corner: texels (x..x+1, y..y+1) in the
            // order (x,y+1), (x+1,y+1), (x+1,y), (x,y).
            vec4 stored = textureGather(iridiumDirectionalShadowMap,
                vec3((vec2(x, y) + vec2(1.0)) * inverseSize, float(layer)));
            vec2 d0 = vec2(x, y) - position;
            vec2 d1 = d0 + vec2(1.0);
            vec2 weightX = vec2(iridiumShadowCubicBSpline(d0.x * inverseScale),
                iridiumShadowCubicBSpline(d1.x * inverseScale));
            vec2 weightY = vec2(iridiumShadowCubicBSpline(d0.y * inverseScale),
                iridiumShadowCubicBSpline(d1.y * inverseScale));
            // Texel order (x,y), (x+1,y), (x,y+1), (x+1,y+1).
            vec4 weights = vec4(weightX.x * weightY.x, weightX.y * weightY.x,
                weightX.x * weightY.y, weightX.y * weightY.y);
            vec2 d10 = vec2(d1.x, d0.y);
            vec2 d01 = vec2(d0.x, d1.y);
            vec4 references = vec4(
                iridiumShadowReceiverPlaneReferenceAt(referenceDepth,
                    depthGradient, d0 * inverseSize, correctionPerTexel,
                    length(d0)),
                iridiumShadowReceiverPlaneReferenceAt(referenceDepth,
                    depthGradient, d10 * inverseSize, correctionPerTexel,
                    length(d10)),
                iridiumShadowReceiverPlaneReferenceAt(referenceDepth,
                    depthGradient, d01 * inverseSize, correctionPerTexel,
                    length(d01)),
                iridiumShadowReceiverPlaneReferenceAt(referenceDepth,
                    depthGradient, d1 * inverseSize, correctionPerTexel,
                    length(d1)));
            visibility += dot(weights,
                vec4(lessThanEqual(references, stored.wzxy)));
            totalWeight += dot(weights, vec4(1.0));
        }
    }
    return visibility / max(totalWeight, 1.0e-6);
}

float iridiumDirectionalShadowHardFilter(uint layer, vec2 uv,
    float referenceDepth, vec2 depthGradient, float correctionPerTexel) {
    return iridiumDirectionalShadowSmoothFilter(layer, uv,
        IRIDIUM_SHADOW_HARD_FILTER_SCALE, referenceDepth, depthGradient,
        correctionPerTexel);
}

// Raw-depth blocker search: x is the average blocker depth, y the blocker count.
vec2 iridiumDirectionalShadowBlockerSearch(uint layer, vec2 uv,
    float searchRadius, uint sampleCount, float rotation,
    float referenceDepth, vec2 depthGradient, float correctionPerTexel) {
    vec2 texel = 1.0 / vec2(textureSize(iridiumDirectionalShadowMap, 0).xy);
    float blockerDepth = 0.0;
    uint blockerCount = 0u;
    for (uint sampleIndex = 0u; sampleIndex < 32u; ++sampleIndex) {
        if (sampleIndex >= sampleCount) break;
        vec2 disk = iridiumShadowDiskSample(sampleIndex, sampleCount,
            rotation) * searchRadius;
        vec2 sampleUv = clamp(uv + disk * texel, vec2(0.0), vec2(1.0));
        float storedDepth = texture(iridiumDirectionalShadowMap,
            vec3(sampleUv, float(layer))).r;
        if (storedDepth < iridiumShadowReceiverPlaneReferenceAt(
                referenceDepth, depthGradient, sampleUv - uv,
                correctionPerTexel, length(disk))) {
            blockerDepth += storedDepth;
            ++blockerCount;
        }
    }
    return vec2(blockerCount == 0u ? 0.0 : blockerDepth / float(blockerCount),
        float(blockerCount));
}

float iridiumDirectionalShadowDiskFilter(uint layer, vec2 uv,
    float penumbraRadius, uint sampleCount, float rotation,
    float referenceDepth, vec2 depthGradient, float correctionPerTexel) {
    vec2 texel = 1.0 / vec2(textureSize(iridiumDirectionalShadowMap, 0).xy);
    float visibility = 0.0;
    for (uint sampleIndex = 0u; sampleIndex < 64u; ++sampleIndex) {
        if (sampleIndex >= sampleCount) break;
        vec2 offset = iridiumShadowDiskSample(sampleIndex, sampleCount,
            rotation) * penumbraRadius * texel;
        visibility += iridiumDirectionalShadowBilinearCompare(layer,
            clamp(uv + offset, vec2(0.0), vec2(1.0)), uv, referenceDepth,
            depthGradient, correctionPerTexel);
    }
    return visibility / float(sampleCount);
}

uint iridiumDirectionalShadowOwner(uint lightSlot) {
    for (uint shadowIndex = 0u; shadowIndex < 2u; ++shadowIndex)
        if (iridiumShadowMetadata[shadowIndex].w != 0u &&
            iridiumShadowMetadata[shadowIndex].x == lightSlot)
            return shadowIndex;
    return 2u;
}

uint iridiumDirectionalShadowCascade(uint shadowIndex, float viewDepth) {
    if (viewDepth <= iridiumShadowSplitFar[shadowIndex].x) return 0u;
    if (viewDepth <= iridiumShadowSplitFar[shadowIndex].y) return 1u;
    if (viewDepth <= iridiumShadowSplitFar[shadowIndex].z) return 2u;
    return 3u;
}

vec3 iridiumDirectionalShadowCascadeDebug(float viewDepth) {
    uint shadowIndex = iridiumShadowMetadata[0].w != 0u ? 0u : 1u;
    if (viewDepth > iridiumShadowSplitFar[shadowIndex].w)
        return vec3(0.0);
    uint cascade = iridiumDirectionalShadowCascade(shadowIndex, viewDepth);
    if (iridiumShadowMetadata[shadowIndex].w == 0u ||
        (iridiumShadowMetadata[shadowIndex].y & (1u << cascade)) == 0u)
        return vec3(0.0);
    const vec3 colors[4] = vec3[4](vec3(1.0, 0.08, 0.04),
        vec3(0.04, 1.0, 0.08), vec3(0.05, 0.2, 1.0),
        vec3(1.0, 0.85, 0.05));
    if (cascade == 3u ||
        (iridiumShadowMetadata[shadowIndex].y &
            (1u << (cascade + 1u))) == 0u)
        return colors[cascade];
    float splitNear = cascade == 0u ? 0.0 :
        iridiumShadowSplitFar[shadowIndex][cascade - 1u];
    float blendWidth = (iridiumShadowSplitFar[shadowIndex][cascade] -
        splitNear) * 0.1;
    float blend = smoothstep(iridiumShadowSplitFar[shadowIndex][cascade] -
        blendWidth, iridiumShadowSplitFar[shadowIndex][cascade], viewDepth);
    return mix(colors[cascade], colors[cascade + 1u], blend);
}

float iridiumSampleDirectionalShadowCascade(uint shadowIndex, uint cascade,
    IridiumShadowReceiver receiver, vec3 surfaceToLight) {
    uint layer = iridiumShadowMetadata[shadowIndex].z + cascade;
    float texelWorldSize =
        iridiumShadowTexelWorldSize[shadowIndex][cascade];
    float normalOffsetScale = iridiumShadowNormalOffsetScale(
        receiver.geometricNormal, surfaceToLight,
        iridiumShadowBiasParameters.w);
    vec3 offsetWorldPosition = receiver.worldPosition +
        receiver.geometricNormal * texelWorldSize * normalOffsetScale;
    vec4 clip = iridiumWorldToShadowClip[layer] *
        vec4(offsetWorldPosition, 1.0);
    vec3 coordinate = clip.xyz / clip.w;
    vec2 uv = coordinate.xy * 0.5 + 0.5;
    if (coordinate.z <= 0.0 || coordinate.z >= 1.0 ||
        any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 1.0;
    float noL = clamp(dot(receiver.shadingNormal, surfaceToLight), 0.0, 1.0);
    float depthSpan = iridiumShadowDepthSpanMeters[shadowIndex][cascade];
    float receiverWorldBias = texelWorldSize *
        iridiumShadowBiasParameters.z * mix(1.0, 2.0, 1.0 - noL);
    float receiverBias = receiverWorldBias / max(depthSpan, 0.000001);
    float referenceDepth = coordinate.z - receiverBias;
    uvec4 filterMetadata = iridiumShadowFilterMetadata[shadowIndex];
    vec4 filterParameters = iridiumShadowFilterParameters[shadowIndex];
    vec4 clipDx = iridiumWorldToShadowClip[layer] *
        vec4(receiver.worldPositionDx, 0.0);
    vec4 clipDy = iridiumWorldToShadowClip[layer] *
        vec4(receiver.worldPositionDy, 0.0);
    vec2 depthGradient = iridiumShadowReceiverPlaneGradient(
        clipDx.xy * 0.5, clipDy.xy * 0.5, clipDx.z, clipDy.z);
    // The configured plane clamp, in depth per shadow texel of tap distance.
    float correctionPerTexel = filterParameters.z * texelWorldSize /
        max(depthSpan, 0.000001);
    if (filterMetadata.z != 0u && filterMetadata.x != 0u &&
        filterParameters.x > 0.0) {
        float maximumRadius = filterParameters.y;
        float searchRadius = iridiumShadowSearchRadius(filterParameters.x *
            coordinate.z * depthSpan / max(texelWorldSize, 0.000001),
            maximumRadius);
        float rotation = iridiumShadowRotation(gl_FragCoord.xy);
        vec2 blockers = iridiumDirectionalShadowBlockerSearch(layer, uv,
            searchRadius, filterMetadata.x, rotation, referenceDepth,
            depthGradient, correctionPerTexel);
        if (blockers.y == 0.0) return 1.0;
        float penumbraRadius = clamp((referenceDepth - blockers.x) *
            depthSpan * filterParameters.x /
            max(texelWorldSize, 0.000001), 0.0, maximumRadius);
        if (penumbraRadius >= IRIDIUM_SHADOW_SMOOTH_LIMIT)
            return iridiumDirectionalShadowDiskFilter(layer, uv,
                penumbraRadius, max(filterMetadata.y, 1u), rotation,
                referenceDepth, depthGradient, correctionPerTexel);
        float smoothVisibility = iridiumDirectionalShadowSmoothFilter(layer,
            uv, iridiumShadowSmoothFilterScale(penumbraRadius),
            referenceDepth, depthGradient, correctionPerTexel);
        if (penumbraRadius <= IRIDIUM_SHADOW_SMOOTH_BLEND_START)
            return smoothVisibility;
        // Both filters have the same spread here, so the hand-off is not seen.
        return mix(smoothVisibility, iridiumDirectionalShadowDiskFilter(layer,
            uv, penumbraRadius, max(filterMetadata.y, 1u), rotation,
            referenceDepth, depthGradient, correctionPerTexel),
            smoothstep(IRIDIUM_SHADOW_SMOOTH_BLEND_START,
                IRIDIUM_SHADOW_SMOOTH_LIMIT, penumbraRadius));
    }

    return iridiumDirectionalShadowHardFilter(layer, uv, referenceDepth,
        depthGradient, correctionPerTexel);
}

// Diagnostic only (debug views 25 and 26). Repeats the primary cascade's
// receiver setup from iridiumSampleDirectionalShadowCascade (keep the two in
// step) and runs the shared blocker search, without the filter.
vec3 iridiumShadowDiagnosticBand(float value) {
    // <=1 blue, <=2 cyan, <=4 green, <=8 yellow, <=16 orange, <=32 red,
    // above that magenta.
    if (value <= 1.0) return vec3(0.05, 0.15, 1.0);
    if (value <= 2.0) return vec3(0.0, 0.85, 0.9);
    if (value <= 4.0) return vec3(0.1, 0.9, 0.1);
    if (value <= 8.0) return vec3(1.0, 0.9, 0.05);
    if (value <= 16.0) return vec3(1.0, 0.45, 0.0);
    if (value <= 32.0) return vec3(1.0, 0.05, 0.05);
    return vec3(1.0, 0.0, 0.9);
}

vec3 iridiumDirectionalShadowDiagnostic(uint debugView, uint lightSlot,
    IridiumShadowReceiver receiver, vec3 surfaceToLight, float viewDepth) {
    uint shadowIndex = iridiumDirectionalShadowOwner(lightSlot);
    if (shadowIndex == 2u ||
        viewDepth > iridiumShadowSplitFar[shadowIndex].w)
        return vec3(0.0);
    uint cascade = iridiumDirectionalShadowCascade(shadowIndex, viewDepth);
    if ((iridiumShadowMetadata[shadowIndex].y & (1u << cascade)) == 0u)
        return vec3(0.0);
    uint layer = iridiumShadowMetadata[shadowIndex].z + cascade;
    float texelWorldSize =
        iridiumShadowTexelWorldSize[shadowIndex][cascade];
    float normalOffsetScale = iridiumShadowNormalOffsetScale(
        receiver.geometricNormal, surfaceToLight,
        iridiumShadowBiasParameters.w);
    vec3 offsetWorldPosition = receiver.worldPosition +
        receiver.geometricNormal * texelWorldSize * normalOffsetScale;
    vec4 clip = iridiumWorldToShadowClip[layer] *
        vec4(offsetWorldPosition, 1.0);
    vec3 coordinate = clip.xyz / clip.w;
    vec2 uv = coordinate.xy * 0.5 + 0.5;
    if (coordinate.z <= 0.0 || coordinate.z >= 1.0 ||
        any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return vec3(0.0);
    vec2 size = vec2(textureSize(iridiumDirectionalShadowMap, 0).xy);

    if (debugView == 26u) {
        // Shadow texels per screen pixel along the receiver: a checkerboard of
        // shadow-map texels tinted by how many screen pixels one texel spans.
        float pixelWorldSize = max(length(receiver.worldPositionDx),
            length(receiver.worldPositionDy));
        float texelsAcrossPixels = texelWorldSize /
            max(pixelWorldSize, 1.0e-6);
        ivec2 texelCoordinate = ivec2(floor(uv * size));
        float checker = ((texelCoordinate.x + texelCoordinate.y) & 1) == 0
            ? 1.0 : 0.55;
        return iridiumShadowDiagnosticBand(texelsAcrossPixels) * checker;
    }

    float noL = clamp(dot(receiver.shadingNormal, surfaceToLight), 0.0, 1.0);
    float depthSpan = iridiumShadowDepthSpanMeters[shadowIndex][cascade];
    float receiverWorldBias = texelWorldSize *
        iridiumShadowBiasParameters.z * mix(1.0, 2.0, 1.0 - noL);
    float referenceDepth = coordinate.z -
        receiverWorldBias / max(depthSpan, 0.000001);
    uvec4 filterMetadata = iridiumShadowFilterMetadata[shadowIndex];
    vec4 filterParameters = iridiumShadowFilterParameters[shadowIndex];
    if (filterMetadata.z == 0u || filterMetadata.x == 0u ||
        filterParameters.x <= 0.0)
        return vec3(0.3); // contact hardening off: fixed hard filter
    vec4 clipDx = iridiumWorldToShadowClip[layer] *
        vec4(receiver.worldPositionDx, 0.0);
    vec4 clipDy = iridiumWorldToShadowClip[layer] *
        vec4(receiver.worldPositionDy, 0.0);
    vec2 depthGradient = iridiumShadowReceiverPlaneGradient(
        clipDx.xy * 0.5, clipDy.xy * 0.5, clipDx.z, clipDy.z);
    float correctionPerTexel = filterParameters.z * texelWorldSize /
        max(depthSpan, 0.000001);
    float maximumRadius = filterParameters.y;
    float searchRadius = iridiumShadowSearchRadius(filterParameters.x *
        coordinate.z * depthSpan / max(texelWorldSize, 0.000001),
        maximumRadius);
    vec2 blockers = iridiumDirectionalShadowBlockerSearch(layer, uv,
        searchRadius, filterMetadata.x, iridiumShadowRotation(gl_FragCoord.xy),
        referenceDepth, depthGradient, correctionPerTexel);
    if (blockers.y == 0.0) return vec3(0.04); // search found no blocker
    float penumbraRadius = max((referenceDepth - blockers.x) * depthSpan *
        filterParameters.x / max(texelWorldSize, 0.000001), 0.0);
    // White where the physical penumbra is cut by the maximum radius.
    if (penumbraRadius >= maximumRadius) return vec3(1.0);
    return iridiumShadowDiagnosticBand(penumbraRadius);
}

float iridiumDirectionalShadowVisibility(uint lightSlot,
    IridiumShadowReceiver receiver, vec3 surfaceToLight,
    float viewDepth) {
    uint shadowIndex = iridiumDirectionalShadowOwner(lightSlot);
    if (shadowIndex == 2u) return 1.0;
    if (viewDepth > iridiumShadowSplitFar[shadowIndex].w) return 1.0;
    uint cascade = iridiumDirectionalShadowCascade(shadowIndex, viewDepth);
    if ((iridiumShadowMetadata[shadowIndex].y & (1u << cascade)) == 0u)
        return 1.0;
    float visibility = iridiumSampleDirectionalShadowCascade(shadowIndex,
        cascade, receiver, surfaceToLight);
    if (cascade == 3u ||
        (iridiumShadowMetadata[shadowIndex].y &
            (1u << (cascade + 1u))) == 0u)
        return visibility;
    float splitNear = cascade == 0u ? 0.0 :
        iridiumShadowSplitFar[shadowIndex][cascade - 1u];
    float blendWidth = (iridiumShadowSplitFar[shadowIndex][cascade] -
        splitNear) * 0.1;
    float blend = smoothstep(iridiumShadowSplitFar[shadowIndex][cascade] -
        blendWidth, iridiumShadowSplitFar[shadowIndex][cascade], viewDepth);
    if (blend <= 0.0) return visibility;
    float nextVisibility = iridiumSampleDirectionalShadowCascade(shadowIndex,
        cascade + 1u, receiver, surfaceToLight);
    return mix(visibility, nextVisibility, blend);
}

#endif
