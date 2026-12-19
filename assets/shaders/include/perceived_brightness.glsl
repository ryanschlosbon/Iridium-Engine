#ifndef IRIDIUM_PERCEIVED_BRIGHTNESS_GLSL
#define IRIDIUM_PERCEIVED_BRIGHTNESS_GLSL

// M9d D7: perceived brightness (the Helmholtz-Kohlrausch effect), Nayatani (1997)
// for luminous colours. The CPU twin, with the derivation and the choices made, is
// src/renderer/color/PerceivedBrightness.h; keep the two in step.

const float IRIDIUM_PERCEIVED_BRIGHTNESS_MINIMUM = 0.5;
const float IRIDIUM_PERCEIVED_BRIGHTNESS_MAXIMUM = 3.0;

// How much brighter a scene-linear ACEScg colour looks than a grey of the same
// luminance: 1 for a neutral colour.
float iridiumPerceivedBrightnessFactor(vec3 acesCg) {
    // ACEScg (AP1) to CIE XYZ at the ACES white (rows).
    const vec3 toX = vec3(0.6624541811, 0.1340042065, 0.1561876870);
    const vec3 toY = vec3(0.2722287168, 0.6740817658, 0.0536895174);
    const vec3 toZ = vec3(-0.0055746495, 0.0040607335, 1.0103391003);
    vec3 rgb = max(acesCg, vec3(0.0));
    vec3 xyz = vec3(dot(toX, rgb), dot(toY, rgb), dot(toZ, rgb));
    vec3 white = vec3(dot(toX, vec3(1.0)), dot(toY, vec3(1.0)), dot(toZ, vec3(1.0)));
    float denominator = xyz.x + 15.0 * xyz.y + 3.0 * xyz.z;
    if (!(denominator > 1.0e-12)) return 1.0;
    float whiteDenominator = white.x + 15.0 * white.y + 3.0 * white.z;
    float du = 4.0 * xyz.x / denominator - 4.0 * white.x / whiteDenominator;
    float dv = 9.0 * xyz.y / denominator - 9.0 * white.y / whiteDenominator;
    float distance = sqrt(du * du + dv * dv);
    if (!(distance > 1.0e-7)) return 1.0;
    float c = du / distance, s = dv / distance;
    float c2 = c * c - s * s, s2 = 2.0 * s * c;
    float c3 = c * c2 - s * s2, s3 = s * c2 + c * s2;
    float c4 = c2 * c2 - s2 * s2, s4 = 2.0 * s2 * c2;
    float q = -0.01585 - 0.03017 * c - 0.04556 * c2 - 0.02667 * c3 - 0.00295 * c4
        + 0.14592 * s + 0.05084 * s2 - 0.01900 * s3 - 0.00764 * s4;
    float ratio = max(1.3086 + (-0.1340 * q + 0.0872) * 13.0 * distance, 0.0) / 1.3086;
    return clamp(ratio * ratio * ratio, IRIDIUM_PERCEIVED_BRIGHTNESS_MINIMUM,
        IRIDIUM_PERCEIVED_BRIGHTNESS_MAXIMUM);
}

// factor^strength, strength in [0, 1].
float iridiumPerceivedBrightnessFactor(vec3 acesCg, float strength) {
    if (!(strength > 0.0)) return 1.0;
    return pow(iridiumPerceivedBrightnessFactor(acesCg), min(strength, 1.0));
}

#endif
