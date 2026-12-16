#version 450

layout(location = 0) in vec2 fragTexCoord;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D displayLinear;
layout(push_constant) uniform HdrEncodePushConstants {
    float paperWhiteNits;
    float peakNits;
    float ditherStrength;   // M9c C6: 10-bit PQ code steps (0: off)
    uint ditherFrame;
} push;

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


vec3 encodeSt2084FromNits(vec3 nits) {
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    vec3 y = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), vec3(m2));
}

void main() {
    vec3 rec2020Nits = min(max(texture(displayLinear, fragTexCoord).rgb, 0.0) *
        push.paperWhiteNits, vec3(push.peakNits));
    vec3 pq = encodeSt2084FromNits(rec2020Nits);
    if (push.ditherStrength > 0.0)
        pq = ditherCodes(pq, 1023.0, push.ditherStrength, uvec2(gl_FragCoord.xy), push.ditherFrame);
    outColor = vec4(pq, 1.0);
}
