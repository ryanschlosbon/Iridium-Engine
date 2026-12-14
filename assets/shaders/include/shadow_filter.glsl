#ifndef IRIDIUM_SHADOW_FILTER_GLSL
#define IRIDIUM_SHADOW_FILTER_GLSL

const float IRIDIUM_SHADOW_GOLDEN_ANGLE = 2.39996322972865332;

// The receiver contract shared by directional, spot and point shadows (ADR-0010
// decision 4): the geometric normal offsets the receiver, and the world-position
// derivatives give the receiver plane each filter tap is compared against.
struct IridiumShadowReceiver {
    vec3 worldPosition;
    vec3 shadingNormal;
    vec3 geometricNormal;
    vec3 worldPositionDx;
    vec3 worldPositionDy;
};

float iridiumShadowHash(vec2 value) {
    vec3 state = fract(vec3(value.xyx) * 0.1031);
    state += dot(state, state.yzx + 33.33);
    return fract((state.x + state.y) * state.z);
}

vec2 iridiumShadowDiskSample(uint sampleIndex, uint sampleCount,
    float rotation) {
    float index = float(sampleIndex) + 0.5;
    float radius = sqrt(index / max(float(sampleCount), 1.0));
    float angle = index * IRIDIUM_SHADOW_GOLDEN_ANGLE + rotation;
    return vec2(cos(angle), sin(angle)) * radius;
}

float iridiumShadowRotation(vec2 stableCoordinate) {
    return iridiumShadowHash(floor(stableCoordinate)) * 6.28318530717958648;
}

float iridiumShadowCompare(float referenceDepth, float storedDepth) {
    return referenceDepth <= storedDepth ? 1.0 : 0.0;
}

// Geometric-normal receiver offset in shadow texels: front-facing only, fading
// with geometric N.L so normal incidence and back faces are not moved.
float iridiumShadowNormalOffsetScale(vec3 geometricNormal,
    vec3 surfaceToLight, float normalOffsetTexels) {
    float geometricNoL = clamp(dot(geometricNormal, surfaceToLight), 0.0, 1.0);
    return geometricNoL > 0.0
        ? normalOffsetTexels *
            sqrt(max(1.0 - geometricNoL * geometricNoL, 0.0))
        : 0.0;
}

// Receiver-plane depth gradient over shadow-map UV from the UV and depth
// footprints of the screen-space derivatives; degenerate input gives zero.
vec2 iridiumShadowReceiverPlaneGradient(vec2 uvDx, vec2 uvDy,
    float depthDx, float depthDy) {
    float determinant = uvDx.x * uvDy.y - uvDx.y * uvDy.x;
    if (abs(determinant) < 1.0e-12 || isnan(determinant) || isinf(determinant))
        return vec2(0.0);
    vec2 gradient = vec2(
        (depthDx * uvDy.y - depthDy * uvDx.y) / determinant,
        (depthDy * uvDx.x - depthDx * uvDy.x) / determinant);
    return any(isnan(gradient)) || any(isinf(gradient))
        ? vec2(0.0) : gradient;
}

float iridiumShadowReceiverPlaneReference(float referenceDepth,
    vec2 depthGradient, vec2 uvOffset, float maximumCorrection) {
    return referenceDepth + clamp(dot(depthGradient, uvOffset),
        -maximumCorrection, maximumCorrection);
}

// The receiver plane bounded as a slope: correctionPerTexel is the allowance
// for each shadow texel of distance from the receiver (at least one texel's
// worth). A fixed allowance stops following a sloped receiver a few texels out,
// so a wide blocker search or filter counts the receiver as its own blocker.
float iridiumShadowReceiverPlaneReferenceAt(float referenceDepth,
    vec2 depthGradient, vec2 uvOffset, float correctionPerTexel,
    float offsetTexels) {
    return iridiumShadowReceiverPlaneReference(referenceDepth, depthGradient,
        uvOffset, correctionPerTexel * max(offsetTexels, 1.0));
}

// Uniform cubic B-spline, support |x| < 2. It is C2, so a filter weighting
// texel comparisons by it has no slope breaks on the shadow texel grid (a tent
// of bilinear comparisons is piecewise linear on that grid, which a magnified
// shadow shows as steps).
float iridiumShadowCubicBSpline(float x) {
    x = abs(x);
    if (x >= 2.0) return 0.0;
    if (x < 1.0) return (4.0 - 6.0 * x * x + 3.0 * x * x * x) / 6.0;
    float t = 2.0 - x;
    return t * t * t / 6.0;
}

// Narrow penumbrae (radius in shadow texels up to the limit) use a smooth,
// deterministic B-spline filter; the stochastic disk takes over across the
// blend band. Its scale matches the disk's per-axis spread (uniform disk r plus
// bilinear reconstruction: r^2/4 + 1/6 = scale^2/3), and is never narrower
// than the fixed hard-shadow filter (the former 3x3 tent of bilinear
// comparisons, variance 2/3: scale sqrt(2)).
const float IRIDIUM_SHADOW_SMOOTH_BLEND_START = 1.5;
const float IRIDIUM_SHADOW_SMOOTH_LIMIT = 2.0;
const float IRIDIUM_SHADOW_HARD_FILTER_SCALE = 1.41421356237;

float iridiumShadowSmoothFilterScale(float penumbraRadiusTexels) {
    return max(IRIDIUM_SHADOW_HARD_FILTER_SCALE, sqrt(0.75 *
        penumbraRadiusTexels * penumbraRadiusTexels + 0.5));
}

// The blocker search never covers less than the narrow filter's widest
// footprint (2 * scale at the smooth limit, ~3.74 texels) plus a texel of
// sampling margin. A receiver whose search finds nothing is fully lit; with a
// smaller search (a small light's physical search can be under one texel) the
// filter would still have reached blocker texels there, and the cut-off
// followed the shadow texel grid as a hard staircase beside the penumbra.
const float IRIDIUM_SHADOW_MINIMUM_SEARCH_RADIUS = 4.75;

float iridiumShadowSearchRadius(float physicalRadiusTexels,
    float maximumRadiusTexels) {
    return max(clamp(physicalRadiusTexels, 0.0, maximumRadiusTexels),
        IRIDIUM_SHADOW_MINIMUM_SEARCH_RADIUS);
}

// Diagnostics only (debug views 25 and 26, shadow_diagnostics.glsl).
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

// Screen pixels one shadow texel spans along its most magnified axis, from
// the shadow-texel steps per screen pixel in x and y (the columns of the
// screen-to-texel Jacobian; its smallest singular value). Grazing receivers
// stretch texels along one axis, which is where steps show.
float iridiumShadowScreenPixelsPerTexel(vec2 texelsPerPixelX,
    vec2 texelsPerPixelY) {
    float sum = dot(texelsPerPixelX, texelsPerPixelX) +
        dot(texelsPerPixelY, texelsPerPixelY);
    float determinant = texelsPerPixelX.x * texelsPerPixelY.y -
        texelsPerPixelX.y * texelsPerPixelY.x;
    float smallest = 0.5 * (sum - sqrt(max(sum * sum -
        4.0 * determinant * determinant, 0.0)));
    return inversesqrt(max(smallest, 1.0e-12));
}

vec3 iridiumShadowDiagnosticTexelDensity(vec2 texelCoordinate,
    vec2 texelsPerPixelX, vec2 texelsPerPixelY) {
    ivec2 texel = ivec2(floor(texelCoordinate));
    float checker = ((texel.x + texel.y) & 1) == 0 ? 1.0 : 0.55;
    return iridiumShadowDiagnosticBand(iridiumShadowScreenPixelsPerTexel(
        texelsPerPixelX, texelsPerPixelY)) * checker;
}

// The penumbra view's colour: near-black where the blocker search found no
// blocker, white where the maximum radius clamps the physical penumbra.
vec3 iridiumShadowDiagnosticPenumbra(bool blockerFound, float penumbraRadius,
    float maximumRadius) {
    if (!blockerFound) return vec3(0.04);
    if (penumbraRadius >= maximumRadius) return vec3(1.0);
    return iridiumShadowDiagnosticBand(penumbraRadius);
}

#endif
