#pragma once

// M9c C6: final-output dither, the CPU twin of output.frag / hdr_encode.frag
// (ditherTpdf, ditherCodes). Triangular-PDF noise in (-1, 1) per channel: the sum of
// an interleaved-gradient sample (Jimenez 2014: spatially even, offset per frame) and
// an independent PCG3D sample (one call gives all three channels), so the sum is exactly triangular and unbiased.
// Keyed by pixel and a frame counter (mod 64), never wall time. Applied at the last
// integer write: 8-bit sRGB codes (SDR) and 10-bit PQ codes (HDR10); scRGB FP16 gets
// none. Channels exactly at 0 or 1 are left alone (true black stays black on OLED).

#include <cmath>
#include <cstdint>

#include <glm/glm.hpp>

namespace Iridium::Color {

    inline float ditherIgn(glm::vec2 p) noexcept {
        const float inner = p.x * 0.06711056f + p.y * 0.00583715f;
        const float f = 52.9829189f * (inner - std::floor(inner));
        return f - std::floor(f);
    }

    // PCG3D (Jarzynski and Olano 2020): three independent 32-bit outputs per call,
    // one per channel.
    inline glm::uvec3 ditherHash(glm::uvec3 v) noexcept {
        v = v * 1664525u + 1013904223u;
        v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
        v ^= v >> 16u;
        v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
        return v;
    }

    inline glm::vec3 ditherTpdf(glm::uvec2 pixel, uint32_t frame) noexcept {
        frame &= 0x3Fu;
        const glm::vec2 p = glm::vec2(pixel) + static_cast<float>(frame) * 5.588238f;
        // Per channel along different axes (swapped, mirrored): a mere offset gives a
        // phase-shifted copy of the same pattern, correlated up to 0.5 between channels.
        const glm::vec3 u1(ditherIgn(p), ditherIgn(glm::vec2(p.y + 17.0f, p.x + 59.0f)),
            ditherIgn(glm::vec2(p.x + 83.0f, -(p.y + 31.0f))));
        const glm::vec3 u2 = glm::vec3(ditherHash({ pixel, frame }) >> 8u) * (1.0f / 16777216.0f);
        return u1 + u2 - 1.0f;
    }

    // `code` in [0, 1] at `steps` (255 or 1023); strength in code steps.
    inline glm::vec3 ditherCodes(glm::vec3 code, float steps, float strength,
        glm::uvec2 pixel, uint32_t frame) noexcept {
        const glm::vec3 d = glm::clamp(code + ditherTpdf(pixel, frame) * (strength / steps),
            glm::vec3(0.0f), glm::vec3(1.0f));
        glm::vec3 out;
        for (int i = 0; i < 3; ++i) out[i] = (code[i] <= 0.0f || code[i] >= 1.0f) ? code[i] : d[i];
        return out;
    }

} // namespace Iridium::Color
