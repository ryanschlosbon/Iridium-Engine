#ifndef IRIDIUM_POINT_SHADOW_GLSL
#define IRIDIUM_POINT_SHADOW_GLSL

#include "include/shadow_filter.glsl"

#ifndef IRIDIUM_LIGHTING_SET
#error IRIDIUM_LIGHTING_SET must name the shared scene descriptor set
#endif

struct IridiumPointShadowEntry {
    mat4 worldToShadowClip[6];
    vec4 lightPositionFar;
    uvec4 metadata;
    vec4 depthBias;
    vec4 filterParameters;
    uvec4 filterMetadata;
};

layout(set = IRIDIUM_LIGHTING_SET, binding = 24)
    uniform samplerCubeArray iridiumPointShadow256;
layout(set = IRIDIUM_LIGHTING_SET, binding = 25)
    uniform samplerCubeArray iridiumPointShadow512;
layout(set = IRIDIUM_LIGHTING_SET, binding = 26)
    uniform samplerCubeArray iridiumPointShadow1024;
layout(std140, set = IRIDIUM_LIGHTING_SET, binding = 27) uniform
    IridiumPointShadowData {
    IridiumPointShadowEntry iridiumPointShadowEntries[56];
    uvec4 iridiumPointShadowMetadata;
};

float iridiumPointShadowDepth(uint tier, vec3 direction, uint cubeIndex) {
    vec4 coordinate = vec4(direction, float(cubeIndex));
    float storedDepth = 1.0;
    if (tier == 0u)
        storedDepth = texture(iridiumPointShadow256, coordinate).r;
    else if (tier == 1u)
        storedDepth = texture(iridiumPointShadow512, coordinate).r;
    else
        storedDepth = texture(iridiumPointShadow1024, coordinate).r;
    return storedDepth;
}

// The 2x2 texels a linear filter at this direction would read, in the gather
// order (i0,j1), (i1,j1), (i1,j0), (i0,j0). Gather ignores the nearest
// filter of the shared sampler, and cube edges and corners are seamless.
vec4 iridiumPointShadowGather(uint tier, vec3 direction, uint cubeIndex) {
    vec4 coordinate = vec4(direction, float(cubeIndex));
    vec4 storedDepth = vec4(1.0);
    if (tier == 0u)
        storedDepth = textureGather(iridiumPointShadow256, coordinate);
    else if (tier == 1u)
        storedDepth = textureGather(iridiumPointShadow512, coordinate);
    else
        storedDepth = textureGather(iridiumPointShadow1024, coordinate);
    return storedDepth;
}

// The receiver plane in stored projective depth. Over a planar receiver
// 1 / major-axis distance is linear in a direction scaled to unit major-axis
// component (1 / major = dot(n, c) / dot(n, receiver - light)), so the plane's
// stored depth along any direction is dot(depthPerUnitMajor, unitMajor(c))
// up to the constant A, exactly, on whichever cube face c selects. Each
// comparison is against the receiver's biased reference corrected by the
// plane's depth there relative to the receiver's own (centerDepth), bounded
// as a slope: the configured world-texel allowance per texel of distance from
// the receiver (iridiumShadowReceiverPlaneReferenceAt).
struct IridiumPointShadowReceiverPlane {
    vec3 depthPerUnitMajor;
    float centerDepth;
    float reference;
    float correctionPerTexel;
};

vec3 iridiumPointShadowUnitMajor(vec3 direction) {
    vec3 magnitude = abs(direction);
    return direction /
        max(magnitude.x, max(magnitude.y, magnitude.z));
}

float iridiumPointShadowPlaneReference(
    IridiumPointShadowReceiverPlane receiver, float planeDepth,
    float offsetTexels) {
    float allowance = receiver.correctionPerTexel * max(offsetTexels, 1.0);
    return receiver.reference + clamp(planeDepth - receiver.centerDepth,
        -allowance, allowance);
}

float iridiumPointShadowReference(IridiumPointShadowReceiverPlane receiver,
    vec3 sampleDirection, float offsetTexels) {
    return iridiumPointShadowPlaneReference(receiver, dot(
        receiver.depthPerUnitMajor,
        iridiumPointShadowUnitMajor(sampleDirection)), offsetTexels);
}

// The cube face a direction selects (the Vulkan cube face table:
// sc = dot(sAxis, r), tc = dot(tAxis, r), ma = dot(majorAxis, r), face
// coordinates sc / ma and tc / ma in [-1, 1]) and the receiver plane's stored
// depth step per texel along its s and t axes: the plane's depth is affine in
// face coordinates (dot(depthPerUnitMajor, r / ma)).
struct IridiumPointShadowCubeFace {
    vec3 majorAxis;
    vec3 sAxis;
    vec3 tAxis;
    vec2 texelGradient;
};

IridiumPointShadowCubeFace iridiumPointShadowCubeFace(vec3 direction,
    vec3 depthPerUnitMajor, float angularTexel) {
    vec3 magnitude = abs(direction);
    IridiumPointShadowCubeFace face;
    if (magnitude.z >= magnitude.x && magnitude.z >= magnitude.y) {
        float side = direction.z < 0.0 ? -1.0 : 1.0;
        face.majorAxis = vec3(0.0, 0.0, side);
        face.sAxis = vec3(side, 0.0, 0.0);
        face.tAxis = vec3(0.0, -1.0, 0.0);
    } else if (magnitude.y >= magnitude.x) {
        float side = direction.y < 0.0 ? -1.0 : 1.0;
        face.majorAxis = vec3(0.0, side, 0.0);
        face.sAxis = vec3(1.0, 0.0, 0.0);
        face.tAxis = vec3(0.0, 0.0, side);
    } else {
        float side = direction.x < 0.0 ? -1.0 : 1.0;
        face.majorAxis = vec3(side, 0.0, 0.0);
        face.sAxis = vec3(0.0, 0.0, -side);
        face.tAxis = vec3(0.0, -1.0, 0.0);
    }
    face.texelGradient = vec2(dot(depthPerUnitMajor, face.sAxis),
        dot(depthPerUnitMajor, face.tAxis)) * angularTexel;
    return face;
}

// Bilinear reconstruction of four depth comparisons (the directional and spot
// reconstruction, for cube maps) on the cube face the tap direction selects
// (selected per tap: hoisting the receiver's face out of the filter loops
// measured slower). Each texel is compared against
// the receiver plane at its own centre: the plane is evaluated at the tap and
// stepped by the per-texel face gradient. The gather is taken at the
// footprint's shared corner, which selects the same face and 2x2 texels as the
// weights without depending on the hardware's sub-texel rounding; a footprint
// straddling a face edge is gathered a quarter texel inside the face, and the
// hardware's seamless filtering supplies the texels across the edge (at a cube
// corner, the implementation's corner texel). Across an edge the plane is
// extrapolated in this face's projection, which only errs towards lit by up
// to half a texel of depth (the neighbouring face's major distance is larger).
// tapOffsetTexels is the tap's distance from the receiver; the four texels'
// plane allowance adds one texel for their spread around the tap (one scalar:
// per-texel distances cost measurable time across a 48-tap disk).
float iridiumPointShadowBilinearCompare(
    IridiumPointShadowReceiverPlane receiver, uint tier, uint cubeIndex,
    vec3 sampleDirection, float resolution, float angularTexel,
    float tapOffsetTexels) {
    IridiumPointShadowCubeFace face = iridiumPointShadowCubeFace(
        sampleDirection, receiver.depthPerUnitMajor, angularTexel);
    vec2 coordinate = vec2(dot(face.sAxis, sampleDirection),
        dot(face.tAxis, sampleDirection));
    float inverseMajor = 1.0 / dot(face.majorAxis, sampleDirection);
    vec2 pixel = (coordinate * inverseMajor * 0.5 + 0.5) * resolution -
        vec2(0.5);
    vec2 base = floor(pixel);
    vec2 blend = pixel - base;
    float cornerLimit = 1.0 - 0.25 * angularTexel;
    vec2 corner = clamp((base + vec2(1.0)) * angularTexel - vec2(1.0),
        vec2(-cornerLimit), vec2(cornerLimit));
    // Gather order: (i0,j1), (i1,j1), (i1,j0), (i0,j0).
    vec4 storedDepth = iridiumPointShadowGather(tier, face.majorAxis +
        face.sAxis * corner.x + face.tAxis * corner.y, cubeIndex);
    float planeDepth00 = dot(receiver.depthPerUnitMajor, sampleDirection) *
        inverseMajor - dot(face.texelGradient, blend);
    float allowance = receiver.correctionPerTexel * (tapOffsetTexels + 1.0);
    vec4 references = receiver.reference + clamp(planeDepth00 +
        vec4(0.0, face.texelGradient.x, face.texelGradient.y,
            face.texelGradient.x + face.texelGradient.y) -
        receiver.centerDepth, -allowance, allowance);
    // iridiumShadowCompare per texel: (0,0), (1,0), (0,1), (1,1).
    vec4 visible = vec4(lessThanEqual(references, storedDepth.wzxy));
    return mix(mix(visible.x, visible.y, blend.x),
        mix(visible.z, visible.w, blend.x), blend.y);
}

// The directional narrow-penumbra filter on the cube face the receiver's
// direction selects: B-spline-weighted comparisons over every texel in the
// kernel's footprint, in that face's texels (scale <= ~1.94: at most 4x4
// gathers). The receiver plane is affine in face coordinates. Callers use it
// only where the footprint stays on the face (iridiumPointShadowSmoothFit);
// the clamps below just keep every read on the face. (Reading off-face blocks
// per texel measured as an occupancy loss across every main-view shader.)
float iridiumPointShadowSmoothFilter(IridiumPointShadowReceiverPlane receiver,
    uint tier, uint cubeIndex, vec3 direction, float scale,
    float resolution, float angularTexel) {
    IridiumPointShadowCubeFace face = iridiumPointShadowCubeFace(direction,
        receiver.depthPerUnitMajor, angularTexel);
    float inverseMajor = 1.0 / dot(face.majorAxis, direction);
    vec2 position = (vec2(dot(face.sAxis, direction),
        dot(face.tAxis, direction)) * inverseMajor * 0.5 + 0.5) *
        resolution - vec2(0.5); // texel-centre coordinates
    float support = 2.0 * scale;
    int lastTexel = int(resolution) - 1;
    ivec2 first = max(ivec2(floor(position - support)) + ivec2(1),
        ivec2(-1));
    ivec2 last = min(ivec2(ceil(position + support)) - ivec2(1),
        ivec2(lastTexel));
    float cornerLimit = 1.0 - 0.25 * angularTexel;
    float inverseScale = 1.0 / scale;
    float visibility = 0.0;
    float totalWeight = 0.0;
    for (int y = first.y; y <= last.y; y += 2) {
        for (int x = first.x; x <= last.x; x += 2) {
            // Gather order: (x,y+1), (x+1,y+1), (x+1,y), (x,y).
            vec2 corner = clamp((vec2(x, y) + vec2(1.0)) * angularTexel -
                vec2(1.0), vec2(-cornerLimit), vec2(cornerLimit));
            vec4 stored = iridiumPointShadowGather(tier, face.majorAxis +
                face.sAxis * corner.x + face.tAxis * corner.y, cubeIndex);
            vec2 d0 = vec2(x, y) - position;
            vec2 d1 = d0 + vec2(1.0);
            vec2 weightX = vec2(iridiumShadowCubicBSpline(d0.x * inverseScale),
                iridiumShadowCubicBSpline(d1.x * inverseScale));
            vec2 weightY = vec2(iridiumShadowCubicBSpline(d0.y * inverseScale),
                iridiumShadowCubicBSpline(d1.y * inverseScale));
            // Texel order (x,y), (x+1,y), (x,y+1), (x+1,y+1).
            vec4 weights = vec4(weightX.x * weightY.x, weightX.y * weightY.x,
                weightX.x * weightY.y, weightX.y * weightY.y);
            vec4 offsetX = vec4(d0.x, d1.x, d0.x, d1.x);
            vec4 offsetY = vec4(d0.y, d0.y, d1.y, d1.y);
            vec4 allowance = receiver.correctionPerTexel * max(
                sqrt(offsetX * offsetX + offsetY * offsetY), vec4(1.0));
            vec4 references = receiver.reference + clamp(
                face.texelGradient.x * offsetX +
                face.texelGradient.y * offsetY, -allowance, allowance);
            visibility += dot(weights,
                vec4(lessThanEqual(references, stored.wzxy)));
            totalWeight += dot(weights, vec4(1.0));
        }
    }
    return visibility / max(totalWeight, 1.0e-6);
}

// How far the smooth filter's footprint at this scale (in face texels) stays
// on the face the receiver's direction selects: 0 where it would come within
// half a texel of the edge, rising to 1 a texel further in. Across a face
// edge the neighbouring face's texels do not sit on this face's grid, and
// weighting them as if they did shows the seam; the ramp hides the hand-off
// to the disk.
float iridiumPointShadowSmoothFit(vec3 direction, float scale,
    float resolution) {
    vec3 magnitude = abs(direction);
    float major = max(magnitude.x, max(magnitude.y, magnitude.z));
    float minor = magnitude.x >= magnitude.y && magnitude.x >= magnitude.z
        ? max(magnitude.y, magnitude.z)
        : magnitude.y >= magnitude.z ? max(magnitude.x, magnitude.z)
        : max(magnitude.x, magnitude.y);
    float edgeTexels = (1.0 - minor / major) * 0.5 * resolution;
    return clamp(edgeTexels - 2.0 * scale - 0.5, 0.0, 1.0);
}

float iridiumPointShadowVisibility(uint lightSlot, PackedGpuLight lightRecord,
    IridiumShadowReceiver receiver, vec3 surfaceToLight) {
    if ((floatBitsToUint(lightRecord.shapeMetadata.z) &
        IRIDIUM_LIGHT_CASTS_SHADOWS_BIT) == 0u)
        return 1.0;
    uint slot = floatBitsToUint(lightRecord.shapeMetadata.w);
    if (slot == IRIDIUM_INVALID_SHADOW_DATA_SLOT || slot >= 56u)
        return 1.0;
    IridiumPointShadowEntry entry = iridiumPointShadowEntries[slot];
    if (entry.metadata.y == 0u || entry.metadata.x != lightSlot ||
        entry.metadata.z >= 3u)
        return 1.0;
    float resolution = entry.metadata.z == 0u ? 256.0 :
        entry.metadata.z == 1u ? 512.0 : 1024.0;
    float angularTexel = 2.0 / resolution;
    // The geometric-normal offset is sized by the receiver's own texel
    // footprint (ADR-0010 decision 4; the directional contract).
    float normalOffsetScale = iridiumShadowNormalOffsetScale(
        receiver.geometricNormal, surfaceToLight, entry.depthBias.z);
    vec3 offsetWorldPosition = receiver.worldPosition +
        receiver.geometricNormal * (length(receiver.worldPosition -
            entry.lightPositionFar.xyz) * angularTexel * normalOffsetScale);
    vec3 lightToReceiver = offsetWorldPosition - entry.lightPositionFar.xyz;
    float receiverDistance = length(lightToReceiver);
    if (receiverDistance <= 0.00001 ||
        receiverDistance >= entry.lightPositionFar.w)
        return 1.0;
    vec3 direction = lightToReceiver / receiverDistance;
    float majorDistance = max(abs(lightToReceiver.x),
        max(abs(lightToReceiver.y), abs(lightToReceiver.z)));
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
    // Every comparison is against the receiver plane at its own direction,
    // bounded to the configured world-texel allowance (converted to depth
    // through the projection's local slope B / major^2). Derivatives that do
    // not span a plane, or a plane through the light, give no correction.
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
    float safeMajorDistance = max(majorDistance, 0.00001);
    plane.correctionPerTexel = planeValid
        ? entry.depthBias.y * entry.filterParameters.z * worldUnitsPerTexel /
            (safeMajorDistance * receiverDistance)
        : 0.0;
    // Face texels per angular texel (the penumbra's unit, a texel at the face
    // centre) at the receiver, isotropic: 1 / cos of the angle to the face axis.
    float faceTexelScale = receiverDistance / safeMajorDistance;
    float rotation = iridiumShadowRotation(gl_FragCoord.xy);
    // Zero (the hard limit) without contact hardening.
    float penumbraRadius = 0.0;
    if (entry.filterMetadata.z != 0u && entry.filterMetadata.x != 0u &&
        entry.filterParameters.x > 0.0) {
        float texelsPerRadian = resolution * 0.5;
        float maximumRadius = entry.filterParameters.y;
        // In angular texels: at least as many face texels (faceTexelScale >= 1).
        float searchRadius = iridiumShadowSearchRadius(
            entry.filterParameters.x / receiverDistance * texelsPerRadian,
            maximumRadius);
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
                    max(majorDistance, 0.000001);
                ++blockerCount;
            }
        }
        if (blockerCount == 0u) return 1.0;
        blockerDistance /= float(blockerCount);
        float penumbraAngle = entry.filterParameters.x *
            max(receiverDistance - blockerDistance, 0.0) /
            max(blockerDistance * receiverDistance, 0.000001);
        penumbraRadius = clamp(penumbraAngle * texelsPerRadian,
            0.0, maximumRadius);
    }

    // The hand-off is decided in the receiver face's own texels, which the
    // smooth filter works in.
    float faceRadius = penumbraRadius * faceTexelScale;
    float smoothScale = iridiumShadowSmoothFilterScale(faceRadius);
    float smoothVisibility = 0.0;
    float smoothFit = 0.0;
    if (faceRadius < IRIDIUM_SHADOW_SMOOTH_LIMIT) {
        smoothFit = iridiumPointShadowSmoothFit(direction, smoothScale,
            resolution);
        if (smoothFit > 0.0) {
            smoothVisibility = iridiumPointShadowSmoothFilter(plane,
                entry.metadata.z, entry.metadata.w, direction, smoothScale,
                resolution, angularTexel);
            if (smoothFit >= 1.0 &&
                faceRadius <= IRIDIUM_SHADOW_SMOOTH_BLEND_START)
                return smoothVisibility;
        }
    }
    // The stochastic disk of bilinear comparisons (each tap on the face it
    // selects, seamless). Near a face edge it also serves narrow penumbrae
    // with a short tap count, at the smooth filter's spread (uniform disk r
    // plus bilinear: r^2/4 + 1/6 = s^2/3). One loop for both: a second one
    // measured as an occupancy loss.
    bool narrow = faceRadius <= IRIDIUM_SHADOW_SMOOTH_BLEND_START;
    float diskRadius = narrow ? 2.0 * sqrt(max(smoothScale * smoothScale /
        3.0 - 1.0 / 6.0, 0.0)) / faceTexelScale : penumbraRadius;
    uint filterSamples = max(narrow ? min(entry.filterMetadata.y, 12u)
        : entry.filterMetadata.y, 1u);
    float visibility = 0.0;
    for (uint sampleIndex = 0u; sampleIndex < 64u; ++sampleIndex) {
        if (sampleIndex >= filterSamples) break;
        vec2 disk = iridiumShadowDiskSample(sampleIndex,
            filterSamples, rotation) * diskRadius;
        visibility += iridiumPointShadowBilinearCompare(plane,
            entry.metadata.z, entry.metadata.w,
            direction + (tangent * disk.x + bitangent * disk.y) *
                angularTexel, resolution, angularTexel, length(disk));
    }
    visibility /= float(filterSamples);
    if (faceRadius >= IRIDIUM_SHADOW_SMOOTH_LIMIT) return visibility;
    // Both filters have the same spread across the blend band, so the
    // hand-off is not seen.
    return mix(smoothVisibility, visibility, 1.0 - smoothFit * (1.0 -
        smoothstep(IRIDIUM_SHADOW_SMOOTH_BLEND_START,
            IRIDIUM_SHADOW_SMOOTH_LIMIT, faceRadius)));
}

#endif
