#version 450

#include "include/scene_color.glsl"

layout(location = 0) in vec2 fragTexCoord;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D sceneColor;
// M9c C3: a 2D atlas of size x size tiles, one per blue node b at tile
// (b % columns, b / columns), red across and green down (AcesOutputLut::texelIndex);
// the pinned 128^3 is one row of tiles, the pre-C3 layout. Size and shaper span are
// pushed. (A 3D texture cost 13-80 us more at 4K: D-C3 2D atlas.)
layout(set = 0, binding = 1) uniform sampler2D aces2Lut;
layout(set = 0, binding = 2) uniform sampler2D selectionMask;
layout(set = 0, binding = 3) uniform sampler2D opaqueDepth;
// M9.1: per-pixel motion (current minus previous UV), for its debug view.
layout(set = 0, binding = 4) uniform sampler2D motionVectors;
// M9.5: this frame's adapted exposure (y: the multiplier, compensation
// included). Read only in auto-exposure mode; manual mode uses the push EV.
layout(set = 0, binding = 5, std430) readonly buffer ExposureState {
    vec4 exposureState;
};
// M9.4: the bloom chain's level 0 (half resolution, scene-linear, already
// normalised to the scene's energy). Read only when bloom is active.
layout(set = 0, binding = 6) uniform sampler2D bloomChain;
// M9c C5b: the volume / camera grade's parameters (Color::GradeShaderParameters,
// 9 x 1 RGBA32F), read only when packedModes bit 9 is set.
layout(set = 0, binding = 7) uniform sampler2D gradeParameters;
// M9c C5c: the volume grade's look LUT (ColorLut atlas: texel (r + size * b, g)).
layout(set = 0, binding = 8) uniform sampler2D gradeLook;
#ifdef IRIDIUM_LENS
// M9c C9b: the lens flare (quarter resolution, scene-linear AP1, before exposure).
layout(set = 0, binding = 9) uniform sampler2D lensFlare;
#endif
layout(push_constant) uniform OutputPushConstants {
    mat4 inverseViewProjection;
    vec4 gridPlane;
    vec4 gridAxisU;
    vec4 gridSettings;
    float manualExposureEv;
    float paperWhiteNits;
    float peakNits;
    uint packedModes;
    // M9.4: x bloom intensity, y 1 = additive (threshold set).
    // M9c C3: z 1 / the LUT shaper's log2 span, w the LUT size - 1.
    vec4 bloomLut;
#ifdef IRIDIUM_LENS
    // M9c C9 (renderer/rhi/LensEffects.h twin; the lens variant's push block only):
    // A x natural-vignette strength (0: off), y the aperture-to-barrel radius ratio,
    //   z stylistic stops at the corner (0: off), w stylistic falloff.
    // B xy tan of the half field of view, z the stylistic aspect weight, w the
    //   chromatic-aberration magnification at the spectrum's ends (0: off).
    // C x grain sigma in stops (0: off), y grain cell in pixels, z colour, w response.
    // D x the grain frame (bits), y chromatic-aberration samples, z 1: add the lens flare.
    vec4 lensA;
    vec4 lensB;
    vec4 lensC;
    vec4 lensD;
#endif
} push;

uint outputOperator() { return push.packedModes & 0x3u; }
uint outputTransport() { return (push.packedModes >> 2u) & 0x3u; }
bool selectionActive() { return (push.packedModes & (1u << 4u)) != 0u; }
bool gridActive() { return (push.packedModes & (1u << 5u)) != 0u; }
bool motionVectorView() { return (push.packedModes & (1u << 6u)) != 0u; }
bool autoExposure() { return (push.packedModes & (1u << 7u)) != 0u; }
bool bloomActive() { return (push.packedModes & (1u << 8u)) != 0u; }
bool gradeLutActive() { return (push.packedModes & (1u << 9u)) != 0u; }
uint ditherFrame() { return (push.packedModes >> 10u) & 0x3Fu; }   // M9c C6
float ditherStrength() { return push.gridAxisU.w; }               // 0: off
// M9c C6 (renderer/color/OutputDither.h twin): triangular-PDF dither noise in (-1, 1)
// per channel, keyed by pixel and frame (mod 64); exact 0 and 1 stay exact.
float ditherIgn(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
// PCG3D: three independent outputs per call, one per channel.
uvec3 ditherHash(uvec3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}
vec3 ditherTpdf(uvec2 pixel, uint frame) {
    frame &= 0x3Fu;
    vec2 p = vec2(pixel) + float(frame) * 5.588238;
    // Per channel along different axes: an offset alone would correlate channels.
    vec3 u1 = vec3(ditherIgn(p), ditherIgn(vec2(p.y + 17.0, p.x + 59.0)),
        ditherIgn(vec2(p.x + 83.0, -(p.y + 31.0))));
    vec3 u2 = vec3(ditherHash(uvec3(pixel, frame)) >> 8u) * (1.0 / 16777216.0);
    return u1 + u2 - 1.0;
}
vec3 ditherCodes(vec3 code, float steps, float strength, uvec2 pixel, uint frame) {
    vec3 d = clamp(code + ditherTpdf(pixel, frame) * (strength / steps), 0.0, 1.0);
    bvec3 keep = bvec3(code.x <= 0.0 || code.x >= 1.0, code.y <= 0.0 || code.y >= 1.0,
        code.z <= 0.0 || code.z >= 1.0);
    return mix(d, code, keep);
}


// ACEScct (S-2016-001), as ColorScience encodeAcesCct / decodeAcesCct.
const float ACESCCT_A = 10.5402377416545;
const float ACESCCT_B = 0.0729055341958355;
const float ACESCCT_X_BREAK = 0.0078125;
const float ACESCCT_Y_BREAK = 0.155251141552511;
vec3 encodeAcesCct(vec3 v) {
    v = max(v, vec3(0.0));
    return mix((log2(max(v, vec3(1e-30))) + 9.72) / 17.52, ACESCCT_A * v + ACESCCT_B,
        lessThanEqual(v, vec3(ACESCCT_X_BREAK)));
}
vec3 decodeAcesCct(vec3 c) {
    return mix(min(exp2(c * 17.52 - 9.72), vec3(65504.0)), (c - ACESCCT_B) / ACESCCT_A,
        lessThanEqual(c, vec3(ACESCCT_Y_BREAK)));
}

// The volume / camera grade, exactly as Color::ColorGradeFunction::apply (and its CPU
// twin applyGradeShaderParameters): white balance, then in ACEScct contrast about mid
// grey, the ASC CDL with saturation, lift / gamma / gain.
vec4 gradeTexel(int i) { return texelFetch(gradeParameters, ivec2(i, 0), 0); }

vec3 gradeRows(int first, vec3 v) {
    return vec3(dot(gradeTexel(first).xyz, v), dot(gradeTexel(first + 1).xyz, v),
        dot(gradeTexel(first + 2).xyz, v));
}

// M9c C5d: OKLab hues of the Rec.709 primaries and secondaries (ColorGrade.cpp
// HueBandCentres): the hue-band centres, with raised-cosine weights between them.
const float HUE_BAND_CENTRES[6] = float[6](29.2, 109.8, 142.5, 194.8, 264.1, 328.4);

// The perceptual set (ColorGrade.cpp applyPerceptual): OKLab saturation, vibrance,
// six hue bands and shadow / midtone / highlight tints.
vec3 applyPerceptualGrade(vec3 linearValue) {
    vec3 lms = gradeRows(18, linearValue);
    vec3 lab = gradeRows(24, sign(lms) * pow(abs(lms), vec3(1.0 / 3.0)));
    float lightness = lab.x;
    if (!(lightness > 1.0e-7)) return linearValue;
    float chroma = length(lab.yz);
    float hue = degrees(atan(lab.z, lab.y));
    float relativeChroma = chroma / lightness;
    vec4 global = gradeTexel(9);
    chroma *= global.x;
    chroma *= 1.0 + global.y * (1.0 - clamp(relativeChroma / 0.3, 0.0, 1.0));
    float h = hue - 360.0 * floor(hue / 360.0);
    if (h < HUE_BAND_CENTRES[0]) h += 360.0;
    int i = 5;
    for (int k = 0; k < 5; ++k)
        if (h >= HUE_BAND_CENTRES[k] && h < HUE_BAND_CENTRES[k + 1]) { i = k; break; }
    int j = (i + 1) % 6;
    float next = j == 0 ? HUE_BAND_CENTRES[0] + 360.0 : HUE_BAND_CENTRES[j];
    float wi = 0.5 * (1.0 + cos(3.14159265 * (h - HUE_BAND_CENTRES[i]) / (next - HUE_BAND_CENTRES[i])));
    vec3 band = wi * gradeTexel(10 + i).xyz + (1.0 - wi) * gradeTexel(10 + j).xyz;
    float fade = smoothstep(0.0, 0.05, relativeChroma);
    hue += band.x * fade;
    chroma *= 1.0 + (band.y - 1.0) * fade;
    float scale = exp2(band.z * fade / 3.0);
    lightness *= scale;
    chroma *= scale;
    float a = chroma * cos(radians(hue));
    float b = chroma * sin(radians(hue));
    float zoneStops = log2(max(dot(linearValue, vec3(0.2722287, 0.6740818, 0.0536895)), 1.0e-10) / 0.18);
    float shadows = 1.0 - smoothstep(-3.0, -0.5, zoneStops);
    float highlights = smoothstep(0.5, 3.0, zoneStops);
    float midtones = max(1.0 - shadows - highlights, 0.0);
    vec4 tints = gradeTexel(16);
    vec4 tintHigh = gradeTexel(17);
    vec3 weightStrength = vec3(shadows * tints.y, midtones * tints.w, highlights * tintHigh.y);
    vec3 tintHue = radians(vec3(tints.x, tints.z, tintHigh.x));
    a += 0.1 * lightness * dot(weightStrength, cos(tintHue));
    b += 0.1 * lightness * dot(weightStrength, sin(tintHue));
    vec3 root = gradeRows(27, vec3(lightness, a, b));
    return max(gradeRows(21, root * root * root), vec3(0.0));
}

// M9c C5c: tetrahedral look-LUT lookup (ColorLut::sample), input clamped to the domain.
vec3 lookNode(ivec3 i, int size) { return texelFetch(gradeLook, ivec2(i.x + size * i.z, i.y), 0).rgb; }

vec3 sampleLook(vec3 value, vec3 domainMin, vec3 domainMax) {
    int size = textureSize(gradeLook, 0).y;
    vec3 p = clamp((value - domainMin) / (domainMax - domainMin), 0.0, 1.0) * float(size - 1);
    ivec3 base = min(ivec3(p), ivec3(size - 2));
    vec3 f = p - vec3(base);
    vec3 c000 = lookNode(base, size);
    vec3 c111 = lookNode(base + ivec3(1), size);
    if (f.x >= f.y) {
        if (f.y >= f.z) {
            vec3 c100 = lookNode(base + ivec3(1, 0, 0), size);
            vec3 c110 = lookNode(base + ivec3(1, 1, 0), size);
            return c000 + f.x * (c100 - c000) + f.y * (c110 - c100) + f.z * (c111 - c110);
        }
        if (f.x >= f.z) {
            vec3 c100 = lookNode(base + ivec3(1, 0, 0), size);
            vec3 c101 = lookNode(base + ivec3(1, 0, 1), size);
            return c000 + f.x * (c100 - c000) + f.z * (c101 - c100) + f.y * (c111 - c101);
        }
        vec3 c001 = lookNode(base + ivec3(0, 0, 1), size);
        vec3 c101 = lookNode(base + ivec3(1, 0, 1), size);
        return c000 + f.z * (c001 - c000) + f.x * (c101 - c001) + f.y * (c111 - c101);
    }
    if (f.z >= f.y) {
        vec3 c001 = lookNode(base + ivec3(0, 0, 1), size);
        vec3 c011 = lookNode(base + ivec3(0, 1, 1), size);
        return c000 + f.z * (c001 - c000) + f.y * (c011 - c001) + f.x * (c111 - c011);
    }
    if (f.z >= f.x) {
        vec3 c010 = lookNode(base + ivec3(0, 1, 0), size);
        vec3 c011 = lookNode(base + ivec3(0, 1, 1), size);
        return c000 + f.y * (c010 - c000) + f.z * (c011 - c010) + f.x * (c111 - c011);
    }
    vec3 c010 = lookNode(base + ivec3(0, 1, 0), size);
    vec3 c110 = lookNode(base + ivec3(1, 1, 0), size);
    return c000 + f.y * (c010 - c000) + f.x * (c110 - c010) + f.z * (c111 - c110);
}

vec3 applyVolumeGrade(vec3 sceneAcesCg) {
    vec3 linearValue = max(sceneAcesCg, vec3(0.0));
    vec4 flags = gradeTexel(9);
    vec4 lookMin = gradeTexel(30);
    bool interchange = flags.w > 0.5;
    bool look = lookMin.w > 0.5 && textureSize(gradeLook, 0).y >= 2;
    if (interchange || look) {
        vec4 wb0 = gradeTexel(0);
        vec4 wb1 = gradeTexel(1);
        vec4 wb2 = gradeTexel(2);
        if (interchange && wb2.w > 0.5)
            linearValue = max(vec3(dot(wb0.xyz, linearValue), dot(wb1.xyz, linearValue),
                dot(wb2.xyz, linearValue)), vec3(0.0));
        vec3 x = encodeAcesCct(linearValue);
        if (interchange) {
            const float midGrey = (log2(0.18) + 9.72) / 17.52;
            x = (x - midGrey) * wb0.w + midGrey;
            x = pow(max(x * gradeTexel(3).xyz + gradeTexel(4).xyz, vec3(0.0)), gradeTexel(5).xyz);
            float luma = dot(x, vec3(0.2126, 0.7152, 0.0722));
            x = vec3(luma) + (x - vec3(luma)) * wb1.w;
            x = gradeTexel(8).xyz * (x + gradeTexel(6).xyz * (vec3(1.0) - x));
            x = pow(max(x, vec3(0.0)), vec3(1.0) / gradeTexel(7).xyz);
        }
        if (look) {   // M9c C5c: the look LUT closes the ACEScct chain
            vec4 lookMax = gradeTexel(31);
            x = mix(x, sampleLook(x, lookMin.xyz, lookMax.xyz), lookMax.w);
        }
        linearValue = max(decodeAcesCct(x), vec3(0.0));
    }
    // The perceptual set last, on scene colour.
    if (flags.z > 0.5) linearValue = applyPerceptualGrade(linearValue);
    return linearValue;
}

// M9.4: four bilinear taps half a chain texel apart form a 3x3 tent on the
// half-resolution level 0. Without a threshold the composite is the
// energy-conserving lerp; with one, the selected energy is added.
vec3 compositeBloom(vec3 scene) {
    vec2 texel = 0.5 / vec2(textureSize(bloomChain, 0));
    vec3 bloom = (textureLod(bloomChain, fragTexCoord + vec2(-texel.x, -texel.y), 0.0).rgb +
        textureLod(bloomChain, fragTexCoord + vec2(texel.x, -texel.y), 0.0).rgb +
        textureLod(bloomChain, fragTexCoord + vec2(-texel.x, texel.y), 0.0).rgb +
        textureLod(bloomChain, fragTexCoord + vec2(texel.x, texel.y), 0.0).rgb) * 0.25;
    float intensity = push.bloomLut.x;
    // lerp written so that intensity 0 returns the scene exactly (also +Inf).
    return push.bloomLut.y > 0.5 ? scene + bloom * intensity
        : scene * (1.0 - intensity) + bloom * intensity;
}

#ifdef IRIDIUM_LENS
// M9c C9: lens effects (renderer/rhi/LensEffects.h is the CPU twin).
const float LENS_PI = 3.14159265358979;

// The share of an aperture of radius r (<= 1) that a barrel opening of radius 1,
// displaced by d, leaves clear: the optical (cat's-eye) vignetting.
float lensCircleOverlap(float r, float d) {
    if (d <= 1.0 - r) return 1.0;
    if (d >= 1.0 + r) return 0.0;
    float r2 = r * r;
    float a1 = r2 * acos(clamp((d * d + r2 - 1.0) / (2.0 * d * r), -1.0, 1.0));
    float a2 = acos(clamp((d * d + 1.0 - r2) / (2.0 * d), -1.0, 1.0));
    float k = 0.5 * sqrt(max((-d + r + 1.0) * (d + r - 1.0) * (d - r + 1.0) * (d + r + 1.0), 0.0));
    return clamp((a1 + a2 - k) / (LENS_PI * r2), 0.0, 1.0);
}

float lensVignette(vec2 uv) {
    float v = 1.0;
    vec2 d = uv * 2.0 - 1.0;
    if (push.lensA.x > 0.0) {
        vec2 t = d * push.lensB.xy;
        float tan2 = dot(t, t);
        float cos2 = 1.0 / (1.0 + tan2);
        float natural = cos2 * cos2 * lensCircleOverlap(push.lensA.y, 0.6 * sqrt(tan2));
        v *= exp2(push.lensA.x * log2(max(natural, 1.0e-6)));
    }
    if (push.lensA.z > 0.0) {
        vec2 a = vec2(d.x * push.lensB.z, d.y);
        float r = sqrt(dot(a, a) / (push.lensB.z * push.lensB.z + 1.0));
        v *= exp2(-push.lensA.z * pow(r, push.lensA.w));
    }
    return v;
}

// Weights of a sample at u (0 the blue end of the spectrum, 1 the red end), per
// channel; normalised per channel over the samples, so neutrals stay neutral.
vec3 lensSpectralWeight(float u) {
    vec3 x = (vec3(u) - vec3(0.85, 0.5, 0.15)) / 0.35;
    return max(vec3(1.0) - x * x, vec3(0.0));
}

vec3 lensDispersedScene(vec2 uv) {
    int count = int(push.lensD.y);
    vec2 offset = uv - 0.5;
    vec3 sum = vec3(0.0);
    vec3 weights = vec3(0.0);
    for (int i = 0; i < count; ++i) {
        float u = (float(i) + 0.5) / float(count);
        vec3 w = lensSpectralWeight(u);
        float scale = 1.0 + push.lensB.w * (2.0 * u - 1.0);
        sum += w * texture(sceneColor, 0.5 + offset * scale).rgb;
        weights += w;
    }
    return sum / weights;
}

// Unit-variance triangular noise per channel at a grain cell (PCG3D).
vec3 grainCell(vec2 cell, uint frame) {
    uvec2 c = uvec2(ivec2(cell) + ivec2(32768));
    uvec3 a = ditherHash(uvec3(c, frame));
    uvec3 b = ditherHash(uvec3(c.yx ^ uvec2(0x5bd1e995u, 0x27d4eb2du), frame + 0x9e3779b9u));
    vec3 u = vec3(a >> 8u) * (1.0 / 16777216.0) + vec3(b >> 8u) * (1.0 / 16777216.0) - 1.0;
    return u * 2.449489743;
}

vec3 grainNoise(vec2 pixel, float cellPixels, uint frame) {
    if (cellPixels <= 1.0) return grainCell(floor(pixel), frame);
    vec2 p = pixel / cellPixels - 0.5;
    vec2 i = floor(p);
    vec2 f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    vec3 n = mix(mix(grainCell(i, frame), grainCell(i + vec2(1.0, 0.0), frame), f.x),
        mix(grainCell(i + vec2(0.0, 1.0), frame), grainCell(i + vec2(1.0), frame), f.x), f.y);
    // Interpolation lowers the variance; restore unit variance exactly.
    vec2 keep = (1.0 - f) * (1.0 - f) + f * f;
    return n * inversesqrt(keep.x * keep.y);
}

// Scene-referred grain on the exposed AP1 colour: a log-exposure perturbation that
// fades toward the highlights. The -sigma^2 ln2 / 2 term keeps the mean exposure (a
// log-normal's mean is exp((sigma ln2)^2 / 2)), so grain adds no brightness.
vec3 applyGrain(vec3 exposed, vec2 pixel) {
    vec3 g = grainNoise(pixel, push.lensC.y, floatBitsToUint(push.lensD.x));
    float a = push.lensC.z;
    float mono = (g.r + g.g + g.b) * 0.5773502692;
    vec3 n = mix(vec3(mono), g, a) *
        inversesqrt((1.0 - a) * (1.0 - a) + a * a + 1.1547005384 * a * (1.0 - a));
    float luminance = max(dot(exposed, vec3(0.2722287168, 0.6740817658, 0.0536895174)), 1.0e-6);
    float sigma = push.lensC.x / (1.0 + push.lensC.w * luminance / 0.18);
    return exposed * exp2(sigma * n - 0.3465735903 * sigma * sigma);
}
#endif

// Hue is the screen-space direction, brightness log2 of the pixels moved
// (white at 64 px); black is no motion and magenta no previous position.
vec3 motionVectorColor(vec2 motion) {
    if (any(greaterThanEqual(abs(motion), vec2(3.5)))) return vec3(1.0, 0.0, 1.0);
    vec2 pixels = motion * vec2(textureSize(motionVectors, 0));
    float magnitude = length(pixels);
    if (magnitude < 1.0e-4) return vec3(0.0);
    float hue = atan(pixels.y, pixels.x) / 6.2831853 + 0.5;
    vec3 rgb = clamp(abs(fract(hue + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0,
        0.0, 1.0);
    float brightness = clamp(log2(1.0 + magnitude) / log2(65.0), 0.0, 1.0);
    return rgb * brightness;
}

// Every table's shaper starts at 2^-10 (OutputLutShape); the top and size vary
// (pinned Academy 128^3 [2^-10, 2^16]; generated 192^3 fitted to the input clamp).
const float LUT_MIN_LOG2 = -10.0;

// Tiles per atlas row, pushed in packedModes bits 16-31 (a texture-size query here
// cost ~14 us at 4K: each pixel waited on it before its first fetch).
int lutTileColumns() { return int(push.packedModes >> 16u); }

ivec2 lutTile(int blue, int size, int columns) {
    // Exact in float for these small integers: one reciprocal, not an integer divide.
    int row = int((float(blue) + 0.5) / float(columns));
    return ivec2((blue - row * columns) * size, row * size);
}

// Node (red, green) of the blue tile `tile`.
vec3 lutTexel(ivec2 tile, ivec2 redGreen) {
    return texelFetch(aces2Lut, tile + redGreen, 0).rgb;
}

vec3 sampleAces2Encoded(vec3 sceneAcesCg) {
    vec3 safeValue;
    for (int channel = 0; channel < 3; ++channel) {
        float value = sceneAcesCg[channel];
        safeValue[channel] = isnan(value) || value < 0.0 ? 0.0 :
            (isinf(value) ? 65536.0 : value);
    }
    // The reciprocal is pushed: the pre-C3 shader's constant division compiled to
    // this multiply, so the pinned tables give the same bytes.
    float inverseLogRange = push.bloomLut.z;
    int lastNode = int(push.bloomLut.w);
    vec3 shaper = clamp((log2(safeValue + exp2(LUT_MIN_LOG2)) -
        LUT_MIN_LOG2) * inverseLogRange, 0.0, 1.0) *
        push.bloomLut.w;
    ivec3 lower = ivec3(floor(shaper));
    ivec3 upper = min(lower + ivec3(1), ivec3(lastNode));
    vec3 f = shaper - vec3(lower);
    int size = lastNode + 1;
    int columns = lutTileColumns();
    ivec2 tileLower = lutTile(lower.b, size, columns);
    ivec2 tileUpper = lutTile(upper.b, size, columns);
    vec3 result;
    if (f.r >= f.g) {
        if (f.g >= f.b) {
            result = (1.0 - f.r) * lutTexel(tileLower, lower.rg);
            result += (f.r - f.g) * lutTexel(tileLower, ivec2(upper.r, lower.g));
            result += (f.g - f.b) * lutTexel(tileLower, ivec2(upper.r, upper.g));
            result += f.b * lutTexel(tileUpper, upper.rg);
        } else if (f.r >= f.b) {
            result = (1.0 - f.r) * lutTexel(tileLower, lower.rg);
            result += (f.r - f.b) * lutTexel(tileLower, ivec2(upper.r, lower.g));
            result += (f.b - f.g) * lutTexel(tileUpper, ivec2(upper.r, lower.g));
            result += f.g * lutTexel(tileUpper, upper.rg);
        } else {
            result = (1.0 - f.b) * lutTexel(tileLower, lower.rg);
            result += (f.b - f.r) * lutTexel(tileUpper, ivec2(lower.r, lower.g));
            result += (f.r - f.g) * lutTexel(tileUpper, ivec2(upper.r, lower.g));
            result += f.g * lutTexel(tileUpper, upper.rg);
        }
    } else if (f.b >= f.g) {
        result = (1.0 - f.b) * lutTexel(tileLower, lower.rg);
        result += (f.b - f.g) * lutTexel(tileUpper, ivec2(lower.r, lower.g));
        result += (f.g - f.r) * lutTexel(tileUpper, ivec2(lower.r, upper.g));
        result += f.r * lutTexel(tileUpper, upper.rg);
    } else if (f.b >= f.r) {
        result = (1.0 - f.g) * lutTexel(tileLower, lower.rg);
        result += (f.g - f.b) * lutTexel(tileLower, ivec2(lower.r, upper.g));
        result += (f.b - f.r) * lutTexel(tileUpper, ivec2(lower.r, upper.g));
        result += f.r * lutTexel(tileUpper, upper.rg);
    } else {
        result = (1.0 - f.g) * lutTexel(tileLower, lower.rg);
        result += (f.g - f.r) * lutTexel(tileLower, ivec2(lower.r, upper.g));
        result += (f.r - f.b) * lutTexel(tileLower, ivec2(upper.r, upper.g));
        result += f.b * lutTexel(tileUpper, upper.rg);
    }
    return clamp(result, 0.0, 1.0);
}

vec3 decodeSrgb(vec3 encoded) {
    bvec3 low = lessThanEqual(encoded, vec3(0.04045));
    vec3 linearLow = encoded / 12.92;
    vec3 linearHigh = pow((encoded + 0.055) / 1.055, vec3(2.4));
    return mix(linearHigh, linearLow, low);
}

vec3 decodeSt2084ToNits(vec3 encoded) {
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    vec3 p = pow(clamp(encoded, 0.0, 1.0), vec3(1.0 / m2));
    return 10000.0 * pow(max(p - c1, 0.0) / max(c2 - c3 * p,
        vec3(1e-7)), vec3(1.0 / m1));
}

vec3 linearRec2020ToLinearSrgb(vec3 value) {
    return mat3(
         1.660491, -0.124550, -0.018151,
        -0.587641,  1.132900, -0.100579,
        -0.072850, -0.008349,  1.118730) * value;
}

uint selectionFeedbackAt(ivec2 coordinate) {
    ivec2 size = textureSize(selectionMask, 0);
    float mask = texelFetch(selectionMask,
        clamp(coordinate, ivec2(0), size - ivec2(1)), 0).a;
    // Nonnegative alpha belongs to the regular surface cache, not editor masks.
    return mask < 0.0 ? uint(clamp(-mask, 0.0, 3.0)) : 0u;
}

float selectionOutline() {
    ivec2 center = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(selectionMask, 0);
    float centerMask = float(selectionFeedbackAt(center) & 1u);
    const ivec2 offsets[12] = ivec2[](
        ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1),
        ivec2(-3, 0), ivec2(3, 0), ivec2(0, -3), ivec2(0, 3),
        ivec2(-2, -2), ivec2(2, -2), ivec2(-2, 2), ivec2(2, 2));
    float difference = 0.0;
    for (int index = 0; index < offsets.length(); ++index) {
        float neighbor = float(selectionFeedbackAt(center + offsets[index]) & 1u);
        difference = max(difference, abs(centerMask - neighbor));
    }
    return difference;
}

vec3 applySelectionOutline(vec3 outputValue) {
    if (!selectionActive()) return outputValue;
    bool hovered = (selectionFeedbackAt(ivec2(gl_FragCoord.xy)) & 2u) != 0u;
    bool outlined = selectionOutline() != 0.0;
    if (!hovered && !outlined) return outputValue;
    vec3 cyanLinearSrgb = vec3(0.0, 1.0, 1.0);
    // Tint is an editor display overlay, never a material or scene-HDR edit.
    vec3 feedbackColor = outlined ? cyanLinearSrgb : vec3(1.0, 0.65, 0.15);
    if (outputTransport() == 2u) {
        // HDR10's intermediate UI-composition target is linear Rec.2020 at
        // paper-white-relative scale.
        feedbackColor = mat3(
            0.627404, 0.069097, 0.016391,
            0.329283, 0.919540, 0.088013,
            0.043313, 0.011362, 0.895595) * feedbackColor;
    }
    return outlined ? feedbackColor : mix(outputValue, feedbackColor, 0.18);
}

vec3 editorColor(vec3 linearSrgb) {
    if (outputTransport() != 2u) return linearSrgb;
    return mat3(
        0.627404, 0.069097, 0.016391,
        0.329283, 0.919540, 0.088013,
        0.043313, 0.011362, 0.895595) * linearSrgb;
}

vec3 axisColor(vec3 axis) {
    vec3 absoluteAxis = abs(axis);
    if (absoluteAxis.x >= absoluteAxis.y &&
        absoluteAxis.x >= absoluteAxis.z) {
        return vec3(1.0, 0.36, 0.36);
    }
    if (absoluteAxis.y >= absoluteAxis.z) {
        return vec3(0.36, 0.86, 0.44);
    }
    return vec3(0.28, 0.57, 1.0);
}

float gridLines(vec2 coordinate, float spacing, float widthPixels) {
    vec2 scaled = coordinate / max(spacing, 1e-7);
    vec2 derivative = max(fwidth(scaled), vec2(1e-6));
    vec2 distanceToLine = abs(fract(scaled - 0.5) - 0.5) /
        derivative;
    float distancePixels = min(distanceToLine.x, distanceToLine.y);
    return 1.0 - smoothstep(0.15 * widthPixels, widthPixels,
        distancePixels);
}

float axisLine(float coordinate) {
    float derivative = max(fwidth(coordinate), 1e-6);
    return 1.0 - smoothstep(0.4 * derivative, 1.8 * derivative,
        abs(coordinate));
}

float interleavedGradientNoise(vec2 pixel) {
    // Stable screen-space dither. This is deliberately sub-LSB and only used
    // while the SDR grid is fading, so it breaks quantization bands without
    // becoming visible grain or introducing temporal shimmer.
    return fract(52.9829189 * fract(dot(pixel,
        vec2(0.06711056, 0.00583715))));
}

vec3 applyViewportGrid(vec3 outputValue) {
    if (!gridActive()) return outputValue;

    vec2 ndc = fragTexCoord * 2.0 - 1.0;
    vec4 nearHomogeneous = push.inverseViewProjection *
        vec4(ndc, 0.0, 1.0);
    vec4 farHomogeneous = push.inverseViewProjection *
        vec4(ndc, 1.0, 1.0);
    if (abs(nearHomogeneous.w) < 1e-7 ||
        abs(farHomogeneous.w) < 1e-7) {
        return outputValue;
    }
    vec3 nearWorld = nearHomogeneous.xyz / nearHomogeneous.w;
    vec3 farWorld = farHomogeneous.xyz / farHomogeneous.w;
    vec3 ray = farWorld - nearWorld;
    float rayLength = length(ray);
    if (rayLength < 1e-7) return outputValue;

    vec3 normal = normalize(push.gridPlane.xyz);
    float denominator = dot(normal, ray);
    if (abs(denominator) < 1e-7) return outputValue;
    float rayParameter = -(dot(normal, nearWorld) + push.gridPlane.w) /
        denominator;
    if (rayParameter < 0.0) return outputValue;
    vec3 gridWorld = nearWorld + ray * rayParameter;
    float gridDistance = rayLength * rayParameter;

    vec3 axisU = normalize(push.gridAxisU.xyz);
    vec3 axisV = normalize(cross(normal, axisU));
    vec2 coordinate = vec2(dot(gridWorld, axisU) - push.gridSettings.x,
        dot(gridWorld, axisV) - push.gridSettings.y);
    float baseSpacing = max(push.gridSettings.z, 1e-6);
    float footprint = max(length(vec2(dFdx(coordinate.x),
        dFdy(coordinate.x))), length(vec2(dFdx(coordinate.y),
        dFdy(coordinate.y))));
    float logarithmicLevel = clamp(log(max(footprint * 6.0 /
        baseSpacing, 1e-6)) / log(10.0),
        -3.0, 5.0);
    float level = floor(logarithmicLevel);
    float spacing = baseSpacing * pow(10.0, level);
    float transition = smoothstep(0.0, 1.0, fract(logarithmicLevel));
    float fine = gridLines(coordinate, spacing, 0.90);
    float coarse = gridLines(coordinate, spacing * 10.0, 0.90);
    // At every decade boundary the outgoing coarse grid is exactly the
    // incoming fine grid, so this interpolation has no opacity discontinuity.
    float gridSignal = mix(fine, coarse, transition);
    // The authored world-grid step remains the visual anchor. It is wider and
    // brighter than adaptive subdivisions, but fades once its spacing is too
    // fine for the current pixel footprint to avoid distant moire.
    float authoredResolvable = smoothstep(0.85, 2.5,
        baseSpacing / max(footprint, 1e-7));
    float authoredSignal = gridLines(coordinate, baseSpacing, 1.75) *
        authoredResolvable;

    vec3 rayDirection = ray / rayLength;
    float incidence = abs(dot(rayDirection, normal));
    float horizonFade = smoothstep(0.0, 0.22, incidence);
    float adaptiveAlpha = gridSignal * 0.20;
    float authoredAlpha = authoredSignal * 0.43;
    float alpha = max(adaptiveAlpha, authoredAlpha) *
        horizonFade * push.gridSettings.w;
    vec3 minorColor = editorColor(vec3(0.52, 0.56, 0.63));
    vec3 majorColor = editorColor(vec3(0.70, 0.74, 0.82));
    vec3 color = mix(minorColor, majorColor, authoredSignal);
    float depthVisibility = 1.0;

    // Resolve visibility only after evaluating derivatives so line filtering
    // remains well-defined on pixels adjacent to an opaque silhouette.
    ivec2 depthSize = textureSize(opaqueDepth, 0);
    ivec2 pixel = clamp(ivec2(gl_FragCoord.xy), ivec2(0),
        depthSize - ivec2(1));
    float sceneDepth = texelFetch(opaqueDepth, pixel, 0).r;
    if (sceneDepth < 0.999999) {
        vec4 sceneHomogeneous = push.inverseViewProjection *
            vec4(ndc, sceneDepth, 1.0);
        if (abs(sceneHomogeneous.w) > 1e-7) {
            vec3 sceneWorld = sceneHomogeneous.xyz / sceneHomogeneous.w;
            float sceneDistance = dot(sceneWorld - nearWorld, rayDirection);
            float depthBias = max(0.001, sceneDistance * 2e-5);
            if (gridDistance >= sceneDistance - depthBias)
                depthVisibility = 0.0;
        }
    }

    float alongU = axisLine(coordinate.y);
    float alongV = axisLine(coordinate.x);
    if (alongU > 0.0) {
        color = mix(color, editorColor(axisColor(axisU)), alongU);
        alpha = max(alpha, 0.72 * alongU * horizonFade *
            push.gridSettings.w);
    }
    if (alongV > 0.0) {
        color = mix(color, editorColor(axisColor(axisV)), alongV);
        alpha = max(alpha, 0.72 * alongV * horizonFade *
            push.gridSettings.w);
    }
    if (outputTransport() == 0u) {
        float fadeRegion = smoothstep(0.0, 0.035, alpha) *
            (1.0 - smoothstep(0.35, 0.70, alpha));
        alpha += (interleavedGradientNoise(gl_FragCoord.xy) - 0.5) *
            (1.0 / 255.0) * fadeRegion;
    }
    alpha = clamp(alpha, 0.0, 0.82) * depthVisibility;
    return mix(outputValue, color, alpha);
}

vec3 applyEditorOverlays(vec3 outputValue) {
    return applySelectionOutline(applyViewportGrid(outputValue));
}

void main() {
    if (motionVectorView()) {
        outColor = vec4(motionVectorColor(texelFetch(motionVectors,
            ivec2(gl_FragCoord.xy), 0).xy), 1.0);
        return;
    }
#ifdef IRIDIUM_LENS
    vec3 sceneLinear = push.lensB.w != 0.0 ? lensDispersedScene(fragTexCoord)
        : texture(sceneColor, fragTexCoord).rgb;
#else
    vec3 sceneLinear = texture(sceneColor, fragTexCoord).rgb;
#endif
    if (bloomActive()) sceneLinear = compositeBloom(sceneLinear);
#ifdef IRIDIUM_LENS
    if (push.lensD.z > 0.0) sceneLinear += texture(lensFlare, fragTexCoord).rgb;
#endif
    vec3 sceneAcesCg = sceneLinear *
        (autoExposure() ? exposureState.y : exp2(push.manualExposureEv));
#ifdef IRIDIUM_LENS
    // M9c C9: vignette, then grain on the exposed scene (before the grade and operator).
    sceneAcesCg *= lensVignette(fragTexCoord);
    if (push.lensC.x > 0.0) sceneAcesCg = applyGrain(sceneAcesCg, gl_FragCoord.xy);
#endif
    // M9c C5b: volume / camera grade before the table (which folds the project grade
    // and the operator).
    if (gradeLutActive()) sceneAcesCg = applyVolumeGrade(sceneAcesCg);
    if (outputOperator() == 0u) {
        vec3 encoded = sampleAces2Encoded(sceneAcesCg);
        if (outputTransport() == 0u) {
            // M9c C6: dither the 8-bit sRGB code the attachment will store.
            if (ditherStrength() > 0.0)
                encoded = ditherCodes(clamp(encoded, 0.0, 1.0), 255.0, ditherStrength(),
                    uvec2(gl_FragCoord.xy), ditherFrame());
            outColor = vec4(applyEditorOverlays(decodeSrgb(encoded)), 1.0);
            return;
        }
        vec3 rec2020Nits = decodeSt2084ToNits(encoded);
        vec3 targetNits = outputTransport() == 1u
            ? linearRec2020ToLinearSrgb(rec2020Nits) : rec2020Nits;
        outColor = vec4(applyEditorOverlays(
            min(targetNits, vec3(push.peakNits)) /
                push.paperWhiteNits), 1.0);
        return;
    }
    vec3 linearSrgb = max(acesCgToLinearSrgb(sceneAcesCg), vec3(0.0));
    if (outputOperator() == 2u) {
        outColor = vec4(applyEditorOverlays(
            clamp(linearSrgb, 0.0, 1.0)), 1.0);
        return;
    }
    float a = 2.51; float b = 0.03; float c = 2.43;
    float d = 0.59; float e = 0.14;
    vec3 compatibility = clamp(
        (linearSrgb * (a * linearSrgb + b)) /
        (linearSrgb * (c * linearSrgb + d) + e), 0.0, 1.0);
    outColor = vec4(applyEditorOverlays(compatibility), 1.0);
}
