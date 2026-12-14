#ifndef IRIDIUM_SHADOW_DIAGNOSTICS_GLSL
#define IRIDIUM_SHADOW_DIAGNOSTICS_GLSL

// Shadow filter diagnostics (debug views 25 penumbra and 26 texel density)
// for directional, spot and point shadows, on deferred and forward receivers.
// Diagnostic only: the spot and point functions repeat the receiver setup and
// blocker search of iridiumSpotShadowVisibility and
// iridiumPointShadowVisibility without the filter (keep them in step), so the
// production paths are untouched.
//
// - 26: a checkerboard of the shadow map's texels (spot: atlas texels; point:
//   the texels of the cube face the receiver selects), tinted by how many
//   screen pixels one texel spans along its most magnified axis.
// - 25: the contact-hardening penumbra radius in the texels its filter works
//   in (point: face texels), near-black where the search found no blocker,
//   white where the maximum radius clamps, grey 0.3 where contact hardening
//   is off. Deferred receivers only: forward materials define
//   IRIDIUM_SHADOW_DIAGNOSTIC_DENSITY_ONLY and write dark grey 0.02 (the
//   blocker searches inlined into the forward shaders cost ~0.1 ms on PC3
//   with the view off).
// Black: no shadowed light reaches the receiver, or it lies outside the
// light's shadow map.

#include "include/directional_shadow.glsl"
#include "include/spot_shadow.glsl"
#include "include/point_shadow.glsl"

vec3 iridiumSpotShadowDiagnostic(uint debugView, uint lightSlot,
    PackedGpuLight lightRecord, IridiumShadowReceiver receiver,
    vec3 surfaceToLight) {
    uint slot = floatBitsToUint(lightRecord.shapeMetadata.w);
    if (slot == IRIDIUM_INVALID_SHADOW_DATA_SLOT || slot >= 256u)
        return vec3(0.0);
    IridiumSpotShadowEntry entry = iridiumSpotShadowEntries[slot];
    if (entry.metadata.y == 0u || entry.metadata.x != lightSlot)
        return vec3(0.0);
    float outerCos = max(lightRecord.directionOuterCos.w, 0.0001);
    float tangentHalfFov = sqrt(max(1.0 - outerCos * outerCos, 0.0)) /
        outerCos;
    float innerResolution = entry.atlasScaleBias.x *
        float(iridiumSpotShadowMetadata.x);
    float texelsPerRadian = innerResolution /
        max(2.0 * tangentHalfFov, 0.0001);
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
        return vec3(0.0);
    vec2 atlasUv = localUv * entry.atlasScaleBias.xy +
        entry.atlasScaleBias.zw;
    vec2 atlasSize = vec2(iridiumSpotShadowMetadata.x);
    vec2 texel = 1.0 / atlasSize;
    vec4 clipDx = entry.worldToShadowClip * vec4(receiver.worldPositionDx, 0.0);
    vec4 clipDy = entry.worldToShadowClip * vec4(receiver.worldPositionDy, 0.0);
    vec3 projectedDx = (clipDx.xyz - coordinate * clipDx.w) / clip.w;
    vec3 projectedDy = (clipDy.xyz - coordinate * clipDy.w) / clip.w;
    vec2 uvScale = 0.5 * entry.atlasScaleBias.xy;
    if (debugView == 26u)
        return iridiumShadowDiagnosticTexelDensity(atlasUv * atlasSize,
            projectedDx.xy * uvScale * atlasSize,
            projectedDy.xy * uvScale * atlasSize);

#ifdef IRIDIUM_SHADOW_DIAGNOSTIC_DENSITY_ONLY
    return vec3(0.02); // penumbra view: deferred receivers only
#endif
    if (entry.filterMetadata.z == 0u || entry.filterMetadata.x == 0u ||
        entry.projectionParameters.z <= 0.0)
        return vec3(0.3); // contact hardening off: fixed hard filter
    vec2 minimumUv = entry.atlasScaleBias.zw + texel * 0.5;
    vec2 maximumUv = entry.atlasScaleBias.zw + entry.atlasScaleBias.xy -
        texel * 0.5;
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
    vec2 depthGradient = iridiumShadowReceiverPlaneGradient(
        projectedDx.xy * uvScale, projectedDy.xy * uvScale,
        projectedDx.z, projectedDy.z);
    float correctionPerTexel = entry.biasParameters.y *
        worldUnitsPerTexel * projectionB /
        (receiverDistance * receiverDistance);
    float maximumRadius = float(entry.filterMetadata.w) / 256.0;
    float searchRadius = iridiumShadowSearchRadius(
        entry.projectionParameters.z / receiverDistance * texelsPerRadian,
        maximumRadius);
    float rotation = iridiumShadowRotation(gl_FragCoord.xy);
    float blockerDistance = 0.0;
    uint blockerCount = 0u;
    for (uint sampleIndex = 0u; sampleIndex < 32u; ++sampleIndex) {
        if (sampleIndex >= entry.filterMetadata.x) break;
        vec2 disk = iridiumShadowDiskSample(sampleIndex,
            entry.filterMetadata.x, rotation) * searchRadius;
        vec2 sampleUv = clamp(atlasUv + disk * texel, minimumUv, maximumUv);
        float storedDepth = texture(iridiumSpotShadowAtlas, sampleUv).r;
        if (storedDepth < iridiumShadowReceiverPlaneReferenceAt(
                referenceDepth, depthGradient, sampleUv - atlasUv,
                correctionPerTexel, length(disk))) {
            blockerDistance += projectionB /
                max(projectionA - storedDepth, 0.000001);
            ++blockerCount;
        }
    }
    blockerDistance /= float(max(blockerCount, 1u));
    float penumbraAngle = entry.projectionParameters.z *
        max(receiverDistance - blockerDistance, 0.0) /
        max(blockerDistance * receiverDistance, 0.000001);
    return iridiumShadowDiagnosticPenumbra(blockerCount != 0u,
        penumbraAngle * texelsPerRadian, maximumRadius);
}

vec3 iridiumPointShadowDiagnostic(uint debugView, uint lightSlot,
    PackedGpuLight lightRecord, IridiumShadowReceiver receiver,
    vec3 surfaceToLight) {
    uint slot = floatBitsToUint(lightRecord.shapeMetadata.w);
    if (slot == IRIDIUM_INVALID_SHADOW_DATA_SLOT || slot >= 56u)
        return vec3(0.0);
    IridiumPointShadowEntry entry = iridiumPointShadowEntries[slot];
    if (entry.metadata.y == 0u || entry.metadata.x != lightSlot ||
        entry.metadata.z >= 3u)
        return vec3(0.0);
    float resolution = entry.metadata.z == 0u ? 256.0 :
        entry.metadata.z == 1u ? 512.0 : 1024.0;
    float angularTexel = 2.0 / resolution;
    float normalOffsetScale = iridiumShadowNormalOffsetScale(
        receiver.geometricNormal, surfaceToLight, entry.depthBias.z);
    vec3 offsetWorldPosition = receiver.worldPosition +
        receiver.geometricNormal * (length(receiver.worldPosition -
            entry.lightPositionFar.xyz) * angularTexel * normalOffsetScale);
    vec3 lightToReceiver = offsetWorldPosition - entry.lightPositionFar.xyz;
    float receiverDistance = length(lightToReceiver);
    if (receiverDistance <= 0.00001 ||
        receiverDistance >= entry.lightPositionFar.w)
        return vec3(0.0);
    vec3 direction = lightToReceiver / receiverDistance;
    float majorDistance = max(abs(lightToReceiver.x),
        max(abs(lightToReceiver.y), abs(lightToReceiver.z)));
    float safeMajorDistance = max(majorDistance, 0.00001);

    if (debugView == 26u) {
        // Face coordinates s / m and t / m, and their steps per screen pixel.
        IridiumPointShadowCubeFace face = iridiumPointShadowCubeFace(
            direction, vec3(0.0), angularTexel);
        float major = dot(face.majorAxis, lightToReceiver);
        vec2 faceCoordinate = vec2(dot(face.sAxis, lightToReceiver),
            dot(face.tAxis, lightToReceiver)) / major;
        vec2 dx = (vec2(dot(face.sAxis, receiver.worldPositionDx),
            dot(face.tAxis, receiver.worldPositionDx)) - faceCoordinate *
            dot(face.majorAxis, receiver.worldPositionDx)) / major;
        vec2 dy = (vec2(dot(face.sAxis, receiver.worldPositionDy),
            dot(face.tAxis, receiver.worldPositionDy)) - faceCoordinate *
            dot(face.majorAxis, receiver.worldPositionDy)) / major;
        return iridiumShadowDiagnosticTexelDensity(
            (faceCoordinate * 0.5 + 0.5) * resolution,
            dx * 0.5 * resolution, dy * 0.5 * resolution);
    }

#ifdef IRIDIUM_SHADOW_DIAGNOSTIC_DENSITY_ONLY
    return vec3(0.02); // penumbra view: deferred receivers only
#endif
    if (entry.filterMetadata.z == 0u || entry.filterMetadata.x == 0u ||
        entry.filterParameters.x <= 0.0)
        return vec3(0.3); // contact hardening off: fixed hard filter
    vec3 upReference = abs(direction.y) < 0.99
        ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
    vec3 tangent = normalize(cross(direction, upReference));
    vec3 bitangent = cross(tangent, direction);
    float noL = clamp(dot(receiver.shadingNormal, surfaceToLight), 0.0, 1.0);
    float worldUnitsPerTexel = receiverDistance * angularTexel;
    float receiverWorldBias = worldUnitsPerTexel * entry.depthBias.w *
        mix(1.0, 2.0, 1.0 - noL);
    IridiumPointShadowReceiverPlane plane;
    plane.reference = entry.depthBias.x - entry.depthBias.y /
        max(majorDistance - receiverWorldBias, 0.00001);
    vec3 planeNormal = cross(receiver.worldPositionDx,
        receiver.worldPositionDy);
    float planeLengthSquared = dot(planeNormal, planeNormal);
    planeNormal *= inversesqrt(max(planeLengthSquared, 1.0e-30));
    vec3 depthPerUnitMajor = planeNormal *
        (-entry.depthBias.y / dot(planeNormal, lightToReceiver));
    bool planeValid = planeLengthSquared > 1.0e-24 &&
        !isinf(planeLengthSquared) && !any(isinf(depthPerUnitMajor)) &&
        !any(isnan(depthPerUnitMajor));
    plane.depthPerUnitMajor = planeValid ? depthPerUnitMajor : vec3(0.0);
    plane.centerDepth = dot(plane.depthPerUnitMajor,
        iridiumPointShadowUnitMajor(direction));
    plane.correctionPerTexel = planeValid
        ? entry.depthBias.y * entry.filterParameters.z * worldUnitsPerTexel /
            (safeMajorDistance * receiverDistance)
        : 0.0;
    float faceTexelScale = receiverDistance / safeMajorDistance;
    float texelsPerRadian = resolution * 0.5;
    float maximumRadius = entry.filterParameters.y;
    float searchRadius = iridiumShadowSearchRadius(
        entry.filterParameters.x / receiverDistance * texelsPerRadian,
        maximumRadius);
    float rotation = iridiumShadowRotation(gl_FragCoord.xy);
    float blockerDistance = 0.0;
    uint blockerCount = 0u;
    for (uint sampleIndex = 0u; sampleIndex < 32u; ++sampleIndex) {
        if (sampleIndex >= entry.filterMetadata.x) break;
        vec2 disk = iridiumShadowDiskSample(sampleIndex,
            entry.filterMetadata.x, rotation) * searchRadius;
        vec3 sampleDirection = direction + (tangent * disk.x +
            bitangent * disk.y) * angularTexel;
        float storedDepth = iridiumPointShadowDepth(entry.metadata.z,
            sampleDirection, entry.metadata.w);
        if (storedDepth < iridiumPointShadowReference(plane,
                sampleDirection, length(disk))) {
            float blockerMajor = entry.depthBias.y /
                max(entry.depthBias.x - storedDepth, 0.000001);
            blockerDistance += blockerMajor * receiverDistance /
                safeMajorDistance;
            ++blockerCount;
        }
    }
    blockerDistance /= float(max(blockerCount, 1u));
    float penumbraAngle = entry.filterParameters.x *
        max(receiverDistance - blockerDistance, 0.0) /
        max(blockerDistance * receiverDistance, 0.000001);
    // In face texels, the unit the point filter's hand-off is decided in.
    return iridiumShadowDiagnosticPenumbra(blockerCount != 0u,
        penumbraAngle * texelsPerRadian * faceTexelScale,
        maximumRadius * faceTexelScale);
}

// The diagnostic for the shadowed light contributing the most unshadowed
// direct light at the receiver (the light whose shadow edge is seen there).
vec3 iridiumShadowDiagnostic(uint debugView, IridiumDirectLightRange range,
    IridiumShadowReceiver receiver, float viewDepth) {
    uint lightCount = iridiumDirectLightCount(range);
    uint chosenSlot = 0xffffffffu;
    vec3 chosenDirection = vec3(0.0);
    float chosenWeight = -1.0;
    for (uint index = 0u; index < lightCount; ++index) {
        uint lightSlot = iridiumDirectLightSlot(range, index);
        PackedGpuLight lightRecord = iridiumLights[lightSlot];
        uint flags = floatBitsToUint(lightRecord.shapeMetadata.z);
        uint type = flags & 3u;
        bool shadowed = type == IRIDIUM_LIGHT_TYPE_DIRECTIONAL
            ? iridiumDirectionalShadowOwner(lightSlot) != 2u
            : (flags & IRIDIUM_LIGHT_CASTS_SHADOWS_BIT) != 0u &&
                floatBitsToUint(lightRecord.shapeMetadata.w) !=
                    IRIDIUM_INVALID_SHADOW_DATA_SLOT;
        if (!shadowed) continue;
        IridiumDirectLightSample light = iridiumEvaluateDirectLightSlot(
            lightSlot, receiver.worldPosition, receiver.shadingNormal);
        float weight = dot(light.radiance, vec3(0.2126, 0.7152, 0.0722)) *
            max(dot(receiver.shadingNormal, light.direction), 0.0);
        if (weight > chosenWeight) {
            chosenWeight = weight;
            chosenSlot = lightSlot;
            chosenDirection = light.direction;
        }
    }
    if (chosenSlot == 0xffffffffu) return vec3(0.0);
    PackedGpuLight chosenRecord = iridiumLights[chosenSlot];
    uint chosenType = floatBitsToUint(chosenRecord.shapeMetadata.z) & 3u;
    if (chosenType == IRIDIUM_LIGHT_TYPE_SPOT)
        return iridiumSpotShadowDiagnostic(debugView, chosenSlot,
            chosenRecord, receiver, chosenDirection);
    if (chosenType == IRIDIUM_LIGHT_TYPE_POINT)
        return iridiumPointShadowDiagnostic(debugView, chosenSlot,
            chosenRecord, receiver, chosenDirection);
    return iridiumDirectionalShadowDiagnostic(debugView, chosenSlot, receiver,
        chosenDirection, viewDepth);
}

#endif
