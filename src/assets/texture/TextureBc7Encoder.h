#pragma once

// M7.9.2c: the BC7 encoder for texture products, bc7e.ispc (Binomial LLC,
// Apache-2.0) compiled by the pinned ISPC compiler (cmake/IridiumDependencies.cmake,
// src/assets/CMakeLists.txt). Iteration quality uses bc7e's "veryfast" profile and
// production quality "veryslow" (owner decision 2026-12-05; spike results in
// docs/milestones/M7-completion.md, M7.9.2b).
//
// Determinism contract:
// - one ISA target (avx2-i32x8) and no fast-math, so every AVX2 CPU encodes the
//   same bytes for the same input;
// - floats become 8-bit by clamping to [0, 1] and rounding to nearest;
// - each call to bc7e covers exactly one block row, so a strip of block rows
//   encodes the same bytes as the whole mip;
// - pixels past the image edge repeat the nearest edge pixel.
// Any change to these, the profiles, the ISPC version or the bc7e source must
// change kBc7eCodecContentHash, which is part of every texture CookKey.

#include <cstddef>
#include <cstdint>
#include <span>

namespace Iridium {

    inline constexpr const char* kBc7eCodecId =
        "binomial.bc7e.ispc.b9438627eef73a1157e84201b6fa6eb2ffd6d9f0";
    // SHA-256 of
    // "<kBc7eCodecId>;source-sha256=e10f27ea5993679305537eafd854d9f0b58836470b5646b13858eac5593b4b8f;"
    // "ispc=v1.32.0;target=avx2-i32x8;flags=O2,disable-assertions,no-fast-math;"
    // "input=float-clamp01-round-u8;edge=clamp;call=per-block-row;perceptual=0;"
    // "iteration=veryfast;production=veryslow" (one string, no separators added).
    inline constexpr const char* kBc7eCodecContentHash =
        "13fc0017313e32d2f554a1a642a4db9dc661d72d2ecdc162a68e190e8ed18256";

    enum class Bc7EncodeEffort : uint8_t {
        Iteration,
        Production,
    };

    // True when this CPU and OS can run the AVX2/FMA build of the encoder.
    [[nodiscard]] bool bc7EncoderSupported() noexcept;

    // Encodes block rows [firstBlockRow, firstBlockRow + blockRows) of a
    // width x height RGBA32F image into `output`: 16 bytes per block, block-row
    // major, (width + 3) / 4 blocks per row. Throws std::runtime_error when the
    // CPU is unsupported and std::out_of_range for an invalid range or output.
    // Safe to call concurrently.
    void encodeBc7BlockRows(const float* rgba, uint32_t width, uint32_t height,
        uint32_t firstBlockRow, uint32_t blockRows, Bc7EncodeEffort effort,
        std::span<std::byte> output);

} // namespace Iridium
