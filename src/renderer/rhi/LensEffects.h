#pragma once

#include "renderer/rhi/RenderBackendConfig.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace Iridium::Lens {

    // M9c C9: the lens effects' terms (output.frag's IRIDIUM_LENS block is the GPU twin).

    // The optical (cat's-eye) vignetting model: the aperture stop, of radius
    // min(1, WideOpenFNumber / N) relative to the lens barrel's clear opening, is
    // clipped by that opening displaced by BarrelShift x tan(field angle). Wide open the
    // corners lose about half a stop at a 45 degree vertical field of view; stopped
    // down two stops the clipping is gone, as with real fast lenses.
    inline constexpr float WideOpenFNumber = 1.4f;
    inline constexpr float BarrelShift = 0.6f;
    // Chromatic aberration: strength 1 separates the spectrum's ends by 0.6% of the
    // half-diagonal at the corner (each end is magnified by +/- 0.3%).
    inline constexpr float ChromaticMagnificationPerStrength = 0.003f;
    // Grain: intensity 1 is a log-exposure standard deviation of half a stop (in the
    // shadows; `response` fades it toward the highlights).
    inline constexpr float GrainStopsPerIntensity = 0.5f;

    [[nodiscard]] inline float apertureToBarrelRatio(float fNumber) noexcept {
        return std::clamp(WideOpenFNumber / (std::max)(fNumber, 0.01f), 0.01f, 1.0f);
    }

    // The share of an aperture of radius r (<= 1) left clear by a unit opening
    // displaced by d.
    [[nodiscard]] inline float circleOverlap(float r, float d) noexcept {
        if (d <= 1.0f - r) return 1.0f;
        if (d >= 1.0f + r) return 0.0f;
        constexpr float pi = 3.14159265358979f;
        const float r2 = r * r;
        const float a1 = r2 * std::acos(std::clamp((d * d + r2 - 1.0f) / (2.0f * d * r), -1.0f, 1.0f));
        const float a2 = std::acos(std::clamp((d * d + 1.0f - r2) / (2.0f * d), -1.0f, 1.0f));
        const float k = 0.5f * std::sqrt((std::max)(
            (-d + r + 1.0f) * (d + r - 1.0f) * (d - r + 1.0f) * (d + r + 1.0f), 0.0f));
        return std::clamp((a1 + a2 - k) / (pi * r2), 0.0f, 1.0f);
    }

    // The natural vignette at a field angle (tan), before the strength: cos^4 times the
    // optical vignetting.
    [[nodiscard]] inline float naturalVignette(float tanFieldAngle, float fNumber) noexcept {
        const float cos2 = 1.0f / (1.0f + tanFieldAngle * tanFieldAngle);
        return cos2 * cos2 * circleOverlap(apertureToBarrelRatio(fNumber),
            BarrelShift * tanFieldAngle);
    }

    // The stylistic vignette at ndc (-1..1), aspect = width / height.
    [[nodiscard]] inline float stylisticVignette(float ndcX, float ndcY, float aspect,
        float stops, float falloff, float roundness) noexcept {
        const float weight = 1.0f + (aspect - 1.0f) * roundness;
        const float x = ndcX * weight;
        const float r = std::sqrt((x * x + ndcY * ndcY) / (weight * weight + 1.0f));
        return std::exp2(-stops * std::pow(r, falloff));
    }

    // A chromatic-aberration sample's per-channel weight (u: 0 blue end, 1 red end).
    [[nodiscard]] inline std::array<float, 3> spectralWeight(float u) noexcept {
        constexpr std::array<float, 3> centres{ 0.85f, 0.5f, 0.15f };
        std::array<float, 3> w{};
        for (size_t c = 0; c < 3; ++c) {
            const float x = (u - centres[c]) / 0.35f;
            w[c] = (std::max)(1.0f - x * x, 0.0f);
        }
        return w;
    }

    // The output pass's lens push block (output.frag lensA..lensD).
    struct ShaderParameters {
        std::array<float, 4> a{};
        std::array<float, 4> b{};
        std::array<float, 4> c{};
        std::array<float, 4> d{};
        bool active = false;   // any effect: the lens variant runs
    };

    // `effective` is the frame's settings after the volumes; tanHalfFov from the
    // projection (1 / |P00|, 1 / |P11|); `flare`: the lens flare is composited (C9b).
    [[nodiscard]] inline ShaderParameters shaderParameters(const LensEffectsSettings& effective,
        const PhysicalLensInputs& physical, float tanHalfFovX, float tanHalfFovY,
        uint32_t outputWidth, uint32_t outputHeight, uint32_t frame,
        bool flare = false) noexcept {
        ShaderParameters p{};
        const float aspect = outputHeight > 0
            ? static_cast<float>(outputWidth) / static_cast<float>(outputHeight) : 1.0f;
        const float natural = physical.vignette
            ? std::clamp(physical.vignetteStrength, 0.0f, 1.0f) : 0.0f;
        const float stops = effective.vignette ? std::clamp(effective.vignetteIntensity, 0.0f, 4.0f) : 0.0f;
        p.a = { natural, apertureToBarrelRatio(physical.fNumber), stops,
            std::clamp(effective.vignetteFalloff, 0.5f, 8.0f) };
        const float chromatic = effective.chromaticAberration
            ? std::clamp(effective.chromaticAberrationStrength, 0.0f, 2.0f) *
                ChromaticMagnificationPerStrength : 0.0f;
        p.b = { tanHalfFovX, tanHalfFovY,
            1.0f + (aspect - 1.0f) * std::clamp(effective.vignetteRoundness, 0.0f, 1.0f),
            chromatic };
        const float grain = effective.filmGrain
            ? std::clamp(effective.grainIntensity, 0.0f, 1.0f) * GrainStopsPerIntensity : 0.0f;
        p.c = { grain,
            std::clamp(effective.grainSize, 0.5f, 8.0f) * static_cast<float>(outputHeight) / 1080.0f,
            std::clamp(effective.grainColour, 0.0f, 1.0f),
            std::clamp(effective.grainResponse, 0.0f, 2.0f) };
        float frameBits = 0.0f;
        static_assert(sizeof(frameBits) == sizeof(frame));
        std::memcpy(&frameBits, &frame, sizeof(frame));
        p.d = { frameBits,
            static_cast<float>(std::clamp(effective.chromaticAberrationSamples, 3u, 16u)),
            flare ? 1.0f : 0.0f, 0.0f };
        p.active = natural > 0.0f || stops > 0.0f || chromatic > 0.0f || grain > 0.0f || flare;
        return p;
    }

} // namespace Iridium::Lens
