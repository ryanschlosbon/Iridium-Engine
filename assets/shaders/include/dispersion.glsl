#ifndef IRIDIUM_DISPERSION_GLSL
#define IRIDIUM_DISPERSION_GLSL

// M9d D6: raster dispersion. The CPU twin, with the derivation, is
// src/material/Dispersion.h; keep the two in step. The colour weights are generated
// (tools/color/GenerateDispersionWeights.py).
#include "include/dispersion_data.glsl"

const int IRIDIUM_DISPERSION_MAX_SAMPLES = 64;

// glTF KHR_materials_dispersion: the index of refraction at a wavelength, from the
// index at the d line (587.56 nm) and dispersion = 20 / Abbe number.
float iridiumDispersionIor(float ior, float dispersion, float wavelengthNm) {
    float spread = (ior - 1.0) * dispersion * 0.05;
    return max(ior + spread * (523655.0 / (wavelengthNm * wavelengthNm) - 1.5168),
        1.0);
}

// Sample `index` of `count`, evenly spread over the spectrum and shifted by
// `offset` in [0, 1).
float iridiumDispersionWavelength(int index, int count, float offset) {
    return IRIDIUM_DISPERSION_FIRST_NM + (float(index) + offset) / float(count) *
        (IRIDIUM_DISPERSION_LAST_NM - IRIDIUM_DISPERSION_FIRST_NM);
}

// The ACEScg weight of one of `count` samples at this wavelength. Averaged over
// the offset, the weights of a sample set sum to white.
vec3 iridiumDispersionWeight(float wavelengthNm, int count, bool cie2015) {
    float position = clamp((wavelengthNm - IRIDIUM_DISPERSION_FIRST_NM) /
        IRIDIUM_DISPERSION_STEP_NM, 0.0, float(IRIDIUM_DISPERSION_KNOTS - 1));
    int knot = min(int(position), IRIDIUM_DISPERSION_KNOTS - 2);
    float blend = position - float(knot);
    vec3 density = cie2015
        ? mix(IRIDIUM_DISPERSION_CIE2015[knot],
            IRIDIUM_DISPERSION_CIE2015[knot + 1], blend)
        : mix(IRIDIUM_DISPERSION_CIE1931[knot],
            IRIDIUM_DISPERSION_CIE1931[knot + 1], blend);
    return density * ((IRIDIUM_DISPERSION_LAST_NM - IRIDIUM_DISPERSION_FIRST_NM) /
        float(count));
}

// The per-pixel shift of the sample set. With temporal jitter it differs per pixel
// and advances each frame (sequenceIndex: frames since the last camera cut), so
// the temporal resolve averages many wavelengths.
// Without it the pattern is fixed: a still image is the same every frame.
float iridiumDispersionOffset(vec2 pixel, uint sequenceIndex, bool jitterActive) {
    if (!jitterActive) return 0.5;
    float noise = fract(52.9829189 *
        fract(dot(floor(pixel), vec2(0.06711056, 0.00583715))));
    return fract(noise + float(sequenceIndex & 1023u) * 0.61803399);
}

#endif
