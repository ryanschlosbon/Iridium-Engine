#ifndef IRIDIUM_THIN_FILM_GLSL
#define IRIDIUM_THIN_FILM_GLSL

// M9d D5: spectral thin-film interference. The CPU twin, with the derivation, is
// src/material/ThinFilm.h; keep the two in step. The constants are generated
// (tools/color/FitThinFilmSensitivity.py).
//
// A film's reflectance is an exact series of cosines in the optical path difference.
// Each cosine's colour is the eye's response, a sum of Gaussians times cosines. The
// first IRIDIUM_THIN_FILM_ORDERS terms are summed exactly and the rest in closed
// form, per polarisation, with exact Fresnel coefficients.
#extension GL_EXT_control_flow_attributes : require
#include "include/thin_film_data.glsl"

const int IRIDIUM_THIN_FILM_ORDERS = 2;

// sum over m >= 1 of q^m * W_i(m D) for one Gaussian: two exact terms, then a
// geometric series that keeps the oscillation and fades by a constant ratio.
// cosines: cos(phase), cos(2 phase), cos(3 phase). fades: at D, 2D, 3D, 4D.
vec3 iridiumThinFilmSeries(vec3 q, vec3 cosines, vec4 fades) {
    vec3 q2 = q * q;
    vec3 sum = q * (fades.x * cosines.x) + q2 * (fades.y * cosines.y);
    vec3 ratio = q * (fades.w / max(fades.z, 1.0e-30));
    vec3 denominator = max(vec3(1.0) - 2.0 * ratio * cosines.x + ratio * ratio,
        vec3(1.0e-4));
    return sum + fades.z * (q2 * q) *
        (vec3(cosines.z) - ratio * cosines.y) / denominator;
}

// The real index of refraction with normal-incidence reflectance f0 against air.
vec3 iridiumThinFilmBaseIor(vec3 f0) {
    vec3 root = sqrt(clamp(f0, vec3(0.0), vec3(0.9999)));
    return (vec3(1.0) + root) / (vec3(1.0) - root);
}

// The reflectance, in ACEScg, of a film of index filmIor and thickness thicknessNm
// over a base of reflectance baseF0, seen from air at cosTheta. cie2015 selects the
// observer the constants were fitted for. `gaussians` is how many terms of the eye's
// response are summed: IRIDIUM_THIN_FILM_GAUSSIANS, passed as a run-time value (the
// packed material's) so the loop below stays a loop. With a constant bound the GPU
// compiler unrolls it, and its nine copies slowed every material sharing the shader,
// film or not (M9d gate 4: +0.25 ms on plain glass).
vec3 iridiumThinFilmReflectance(float filmIor, float thicknessNm, float cosTheta,
    vec3 baseF0, bool cie2015, int gaussians) {
    float n2 = max(filmIor, 1.0);
    float cos1 = clamp(cosTheta, 1.0e-4, 1.0);
    float sin1Squared = 1.0 - cos1 * cos1;
    float cos2 = sqrt(1.0 - sin1Squared / (n2 * n2));
    vec3 n3 = iridiumThinFilmBaseIor(baseF0);
    vec3 cos3 = sqrt(vec3(1.0) - sin1Squared / (n3 * n3));

    // Air to film, then film to base: s (perpendicular), then p (parallel).
    float aS = (cos1 - n2 * cos2) / (cos1 + n2 * cos2);
    float aP = (n2 * cos1 - cos2) / (n2 * cos1 + cos2);
    vec3 bS = (n2 * cos2 - n3 * cos3) / (n2 * cos2 + n3 * cos3);
    vec3 bP = (n3 * cos2 - n2 * cos3) / (n3 * cos2 + n2 * cos3);

    vec3 qS = -aS * bS;
    vec3 qP = -aP * bP;
    vec3 scaleS = (1.0 - aS * aS) * (vec3(1.0) - bS * bS) /
        max(vec3(1.0) - qS * qS, vec3(1.0e-6));
    vec3 scaleP = (1.0 - aP * aP) * (vec3(1.0) - bP * bP) /
        max(vec3(1.0) - qP * qP, vec3(1.0e-6));

    float path = 2.0 * n2 * max(thicknessNm, 0.0) * cos2;
    vec3 result = vec3(1.0) - 0.5 * (scaleS + scaleP);
    int count = min(gaussians, IRIDIUM_THIN_FILM_GAUSSIANS);
    [[dont_unroll]] for (int i = 0; i < count; ++i) {
        vec2 centreDecay = cie2015 ? IRIDIUM_THIN_FILM_CENTRE_DECAY_CIE2015[i]
            : IRIDIUM_THIN_FILM_CENTRE_DECAY_CIE1931[i];
        vec3 weight = cie2015 ? IRIDIUM_THIN_FILM_WEIGHT_CIE2015[i]
            : IRIDIUM_THIN_FILM_WEIGHT_CIE1931[i];
        float c1 = cos(6.28318530718 * centreDecay.x * path);
        float c2 = 2.0 * c1 * c1 - 1.0;
        vec3 cosines = vec3(c1, c2, 2.0 * c1 * c2 - c1);
        // The Gaussian's fade at m D is fade^(m^2).
        float fade = exp(-centreDecay.y * path * path);
        float fade2 = fade * fade;
        float fade4 = fade2 * fade2;
        vec4 fades = vec4(fade, fade4, fade4 * fade4 * fade,
            fade4 * fade4 * fade4 * fade4);
        result -= weight * (scaleS * iridiumThinFilmSeries(qS, cosines, fades) +
            scaleP * iridiumThinFilmSeries(qP, cosines, fades));
    }
    return clamp(result, vec3(0.0), vec3(1.0));
}

// The F0 that the Schlick curve to f90 needs to pass through `reflectance` at
// cosTheta: how a reflectance at the view angle enters the specular lobe.
vec3 iridiumThinFilmSchlickF0(vec3 reflectance, vec3 f90, float cosTheta) {
    float x = 1.0 - clamp(cosTheta, 0.0, 1.0);
    float x2 = x * x;
    float weight = min(x2 * x2 * x, 0.9);
    return clamp((reflectance - f90 * weight) / (1.0 - weight), vec3(0.0), vec3(1.0));
}

#endif
