#ifndef IRIDIUM_SPOT_SHADOW_GLSL
#define IRIDIUM_SPOT_SHADOW_GLSL

#include "include/shadow_filter.glsl"

#ifndef IRIDIUM_LIGHTING_SET
#error IRIDIUM_LIGHTING_SET must name the shared scene descriptor set
#endif

struct IridiumSpotShadowEntry {
    mat4 worldToShadowClip;
    vec4 atlasScaleBias;
    uvec4 metadata;
    vec4 biasParameters;
    vec4 projectionParameters;
    uvec4 filterMetadata;
};

layout(set = IRIDIUM_LIGHTING_SET, binding = 22)
    uniform sampler2D iridiumSpotShadowAtlas;
layout(std140, set = IRIDIUM_LIGHTING_SET, binding = 23) uniform
    IridiumSpotShadowData {
    IridiumSpotShadowEntry iridiumSpotShadowEntries[256];
    uvec4 iridiumSpotShadowMetadata;
};

// The tile's texels (x..x+1, y..y+1) in gather order (x,y+1), (x+1,y+1),
// (x+1,y), (x,y). A block inside the tile is one gather at its shared corner;
// a block crossing the tile edge repeats the edge texels (clamp to edge), so
// no filter reads a neighbouring light's tile.
vec4 iridiumSpotShadowGatherBlock(ivec2 texel00, ivec2 minimumPixel,
    ivec2 maximumPixel, vec2 inverseSize) {
    if (all(greaterThanEqual(texel00, minimumPixel)) &&
        all(lessThan(texel00, maximumPixel)))
        return textureGather(iridiumSpotShadowAtlas,
            (vec2(texel00) + vec2(1.0)) * inverseSize);
    ivec2 p00 = clamp(texel00, minimumPixel, maximumPixel);
    ivec2 p11 = clamp(texel00 + ivec2(1), minimumPixel, maximumPixel);
    return vec4(texelFetch(iridiumSpotShadowAtlas, ivec2(p00.x, p11.y), 0).r,
        texelFetch(iridiumSpotShadowAtlas, p11, 0).r,
        texelFetch(iridiumSpotShadowAtlas, ivec2(p11.x, p00.y), 0).r,
        texelFetch(iridiumSpotShadowAtlas, p00, 0).r);
}

// The receiver plane's references at the texels (x..x+1, y..y+1) in the order
// (x,y), (x+1,y), (x,y+1), (x+1,y+1); offset00 is texel (x,y)'s offset from
// the receiver in texels. Each correction is bounded as a slope
// (iridiumShadowReceiverPlaneReferenceAt).
vec4 iridiumSpotShadowBlockReferences(vec2 offset00, float referenceDepth,
    vec2 texelGradient, float correctionPerTexel) {
    vec4 offsetX = offset00.x + vec4(0.0, 1.0, 0.0, 1.0);
    vec4 offsetY = offset00.y + vec4(0.0, 0.0, 1.0, 1.0);
    vec4 allowance = correctionPerTexel * max(
        sqrt(offsetX * offsetX + offsetY * offsetY), vec4(1.0));
    return referenceDepth + clamp(texelGradient.x * offsetX +
        texelGradient.y * offsetY, -allowance, allowance);
}

// Bilinear reconstruction of four depth comparisons, each against the receiver
// plane at its own texel centre (receiverOffset is the sample's offset from
// the receiver in texels).
float iridiumSpotShadowBilinearCompare(vec2 uv, ivec2 minimumPixel,
    ivec2 maximumPixel, vec2 receiverOffset, float referenceDepth,
    vec2 texelGradient, float correctionPerTexel) {
    vec2 size = vec2(iridiumSpotShadowMetadata.x);
    vec2 pixel = uv * size - vec2(0.5);
    vec2 base = floor(pixel);
    vec2 blend = pixel - base;
    vec4 stored = iridiumSpotShadowGatherBlock(ivec2(base), minimumPixel,
        maximumPixel, 1.0 / size);
    vec4 visible = vec4(lessThanEqual(iridiumSpotShadowBlockReferences(
        receiverOffset - blend, referenceDepth, texelGradient,
        correctionPerTexel), stored.wzxy));
    return mix(mix(visible.x, visible.y, blend.x),
        mix(visible.z, visible.w, blend.x), blend.y);
}

// The directional narrow-penumbra filter on the light's atlas tile:
// B-spline-weighted comparisons over every texel in the kernel's footprint
// (scale <= ~1.94 texels: at most 4x4 gathers).
float iridiumSpotShadowSmoothFilter(vec2 atlasUv, ivec2 minimumPixel,
    ivec2 maximumPixel, float scale, float referenceDepth,
    vec2 texelGradient, float correctionPerTexel) {
    vec2 size = vec2(iridiumSpotShadowMetadata.x);
    vec2 inverseSize = 1.0 / size;
    vec2 position = atlasUv * size - vec2(0.5); // texel-centre coordinates
    float support = 2.0 * scale;
    ivec2 first = ivec2(floor(position - support)) + ivec2(1);
    ivec2 last = ivec2(ceil(position + support)) - ivec2(1);
    float inverseScale = 1.0 / scale;
    float visibility = 0.0;
    float totalWeight = 0.0;
    for (int y = first.y; y <= last.y; y += 2) {
        for (int x = first.x; x <= last.x; x += 2) {
            vec4 stored = iridiumSpotShadowGatherBlock(ivec2(x, y),
                minimumPixel, maximumPixel, inverseSize);
            vec2 d0 = vec2(x, y) - position;
            vec2 d1 = d0 + vec2(1.0);
            vec2 weightX = vec2(iridiumShadowCubicBSpline(d0.x * inverseScale),
                iridiumShadowCubicBSpline(d1.x * inverseScale));
            vec2 weightY = vec2(iridiumShadowCubicBSpline(d0.y * inverseScale),
                iridiumShadowCubicBSpline(d1.y * inverseScale));
            vec4 weights = vec4(weightX.x * weightY.x, weightX.y * weightY.x,
                weightX.x * weightY.y, weightX.y * weightY.y);
            visibility += dot(weights, vec4(lessThanEqual(
                iridiumSpotShadowBlockReferences(d0, referenceDepth,
                    texelGradient, correctionPerTexel), stored.wzxy)));
            totalWeight += dot(weights, vec4(1.0));
        }
    }
    return visibility / max(totalWeight, 1.0e-6);
}
float iridiumSpotShadowVisibility(uint lightSlot, PackedGpuLight lightRecord,
    IridiumShadowReceiver receiver, vec3 surfaceToLight) {
    if ((floatBitsToUint(lightRecord.shapeMetadata.z) &
        IRIDIUM_LIGHT_CASTS_SHADOWS_BIT) == 0u)
        return 1.0;
    uint slot = floatBitsToUint(lightRecord.shapeMetadata.w);
    if (slot == IRIDIUM_INVALID_SHADOW_DATA_SLOT || slot >= 256u)
        return 1.0;
    IridiumSpotShadowEntry entry = iridiumSpotShadowEntries[slot];
    if (entry.metadata.y == 0u || entry.metadata.x != lightSlot)
        return 1.0;
    float outerCos = max(lightRecord.directionOuterCos.w, 0.0001);
    float tangentHalfFov = sqrt(max(1.0 - outerCos * outerCos, 0.0)) /
        outerCos;
    float innerResolution = entry.atlasScaleBias.x *
        float(iridiumSpotShadowMetadata.x);
    float texelsPerRadian = innerResolution /
        max(2.0 * tangentHalfFov, 0.0001);
    // The geometric-normal offset is sized by the receiver's own texel
    // footprint (ADR-0010 decision 4; the directional contract).
    vec4 receiverClip = entry.worldToShadowClip *
        vec4(receiver.worldPosition, 1.0);
    float normalOffsetScale = iridiumShadowNormalOffsetScale(
        receiver.geometricNormal, surfaceToLight, entry.biasParameters.z);
    vec3 offsetWorldPosition = receiver.worldPosition +
        receiver.geometricNormal * (max(receiverClip.w, 0.0001) /
            texelsPerRadian * normalOffsetScale);
    vec4 clip = entry.worldToShadowClip * vec4(offsetWorldPosition, 1.0);
    vec3 coordinate = clip.xyz / clip.w;
    vec2 localUv = coordinate.xy * 0.5 + 0.5;
    if (coordinate.z <= 0.0 || coordinate.z >= 1.0 ||
        any(lessThan(localUv, vec2(0.0))) ||
        any(greaterThan(localUv, vec2(1.0))))
        return 1.0;
    vec2 atlasUv = localUv * entry.atlasScaleBias.xy +
        entry.atlasScaleBias.zw;
    vec2 atlasSize = vec2(iridiumSpotShadowMetadata.x);
    vec2 texel = 1.0 / atlasSize;
    vec2 minimumUv = entry.atlasScaleBias.zw + texel * 0.5;
    vec2 maximumUv = entry.atlasScaleBias.zw + entry.atlasScaleBias.xy -
        texel * 0.5;
    ivec2 minimumPixel = ivec2(floor(minimumUv * atlasSize));
    ivec2 maximumPixel = ivec2(floor(maximumUv * atlasSize));
    float receiverDistance = max(clip.w, 0.0001);
    float worldUnitsPerTexel = 2.0 * tangentHalfFov * receiverDistance /
        max(innerResolution, 1.0);
    float nearPlane = entry.projectionParameters.x;
    float farPlane = entry.projectionParameters.y;
    float projectionA = farPlane / max(farPlane - nearPlane, 0.0001);
    float projectionB = farPlane * nearPlane /
        max(farPlane - nearPlane, 0.0001);
    float noL = clamp(dot(receiver.shadingNormal, surfaceToLight), 0.0, 1.0);
    float receiverWorldBias = worldUnitsPerTexel * entry.biasParameters.x *
        mix(1.0, 2.0, 1.0 - noL);
    float biasedDistance = max(receiverDistance - receiverWorldBias,
        nearPlane);
    float receiverBias = projectionB / biasedDistance -
        projectionB / receiverDistance;
    float referenceDepth = coordinate.z - max(receiverBias, 0.0);
    // Perspective depth is affine in shadow UV over a planar receiver, so the
    // directional receiver-plane gradient applies; the world-texel allowance
    // converts to depth through the projection's local slope B / w^2.
    vec4 clipDx = entry.worldToShadowClip * vec4(receiver.worldPositionDx, 0.0);
    vec4 clipDy = entry.worldToShadowClip * vec4(receiver.worldPositionDy, 0.0);
    vec3 projectedDx = (clipDx.xyz - coordinate * clipDx.w) / clip.w;
    vec3 projectedDy = (clipDy.xyz - coordinate * clipDy.w) / clip.w;
    vec2 depthGradient = iridiumShadowReceiverPlaneGradient(
        projectedDx.xy * 0.5 * entry.atlasScaleBias.xy,
        projectedDy.xy * 0.5 * entry.atlasScaleBias.xy,
        projectedDx.z, projectedDy.z);
    // The configured plane clamp, in depth per shadow texel of tap distance.
    float correctionPerTexel = entry.biasParameters.y *
        worldUnitsPerTexel * projectionB /
        (receiverDistance * receiverDistance);
    vec2 texelGradient = depthGradient * texel;
    if (entry.filterMetadata.z != 0u && entry.filterMetadata.x != 0u &&
        entry.projectionParameters.z > 0.0) {
        float maximumRadius = float(entry.filterMetadata.w) / 256.0;
        float searchRadius = iridiumShadowSearchRadius(
            entry.projectionParameters.z / max(receiverDistance, 0.0001) *
            texelsPerRadian, maximumRadius);
        float rotation = iridiumShadowRotation(gl_FragCoord.xy);
        float blockerDistance = 0.0;
        uint blockerCount = 0u;
        for (uint sampleIndex = 0u; sampleIndex < 32u; ++sampleIndex) {
            if (sampleIndex >= entry.filterMetadata.x) break;
            vec2 disk = iridiumShadowDiskSample(sampleIndex,
                entry.filterMetadata.x, rotation) * searchRadius;
            vec2 sampleUv = clamp(atlasUv + disk * texel, minimumUv,
                maximumUv);
            float storedDepth = texture(iridiumSpotShadowAtlas, sampleUv).r;
            if (storedDepth < iridiumShadowReceiverPlaneReferenceAt(
                    referenceDepth, depthGradient, sampleUv - atlasUv,
                    correctionPerTexel, length(disk))) {
                blockerDistance += projectionB /
                    max(projectionA - storedDepth, 0.000001);
                ++blockerCount;
            }
        }
        if (blockerCount == 0u) return 1.0;
        blockerDistance /= float(blockerCount);
        float penumbraAngle = entry.projectionParameters.z *
            max(receiverDistance - blockerDistance, 0.0) /
            max(blockerDistance * receiverDistance, 0.000001);
        float penumbraRadius = clamp(penumbraAngle * texelsPerRadian,
            0.0, maximumRadius);
        float smoothVisibility = 0.0;
        if (penumbraRadius < IRIDIUM_SHADOW_SMOOTH_LIMIT) {
            smoothVisibility = iridiumSpotShadowSmoothFilter(atlasUv,
                minimumPixel, maximumPixel,
                iridiumShadowSmoothFilterScale(penumbraRadius),
                referenceDepth, texelGradient, correctionPerTexel);
            if (penumbraRadius <= IRIDIUM_SHADOW_SMOOTH_BLEND_START)
                return smoothVisibility;
        }
        // Bilinear comparisons, as the directional and point disks.
        float visibility = 0.0;
        uint filterSamples = max(entry.filterMetadata.y, 1u);
        for (uint sampleIndex = 0u; sampleIndex < 64u; ++sampleIndex) {
            if (sampleIndex >= filterSamples) break;
            vec2 disk = iridiumShadowDiskSample(sampleIndex,
                filterSamples, rotation) * penumbraRadius;
            vec2 sampleUv = clamp(atlasUv + disk * texel, minimumUv,
                maximumUv);
            visibility += iridiumSpotShadowBilinearCompare(sampleUv,
                minimumPixel, maximumPixel, (sampleUv - atlasUv) * atlasSize,
                referenceDepth, texelGradient, correctionPerTexel);
        }
        visibility /= float(filterSamples);
        if (penumbraRadius >= IRIDIUM_SHADOW_SMOOTH_LIMIT) return visibility;
        // Both filters have the same spread here, so the hand-off is not seen.
        return mix(smoothVisibility, visibility, smoothstep(
            IRIDIUM_SHADOW_SMOOTH_BLEND_START, IRIDIUM_SHADOW_SMOOTH_LIMIT,
            penumbraRadius));
    }

    return iridiumSpotShadowSmoothFilter(atlasUv, minimumPixel, maximumPixel,
        IRIDIUM_SHADOW_HARD_FILTER_SCALE, referenceDepth, texelGradient,
        correctionPerTexel);
}

#endif
