#include "assets/texture/TextureBc7Encoder.h"

#include "bc7e_ispc.h"

#include <intrin.h>

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace Iridium {

    namespace {

        bool detectAvx2Fma() noexcept {
            int registers[4]{};
            __cpuid(registers, 0);
            if (registers[0] < 7) return false;
            __cpuid(registers, 1);
            const bool fma = (registers[2] & (1 << 12)) != 0;
            const bool osXsave = (registers[2] & (1 << 27)) != 0;
            const bool avx = (registers[2] & (1 << 28)) != 0;
            if (!fma || !osXsave || !avx) return false;
            // The OS must save the XMM and YMM state.
            if ((_xgetbv(0) & 0x6u) != 0x6u) return false;
            __cpuidex(registers, 7, 0);
            return (registers[1] & (1 << 5)) != 0;
        }

        struct Bc7Codec {
            ispc::bc7e_compress_block_params iteration{};
            ispc::bc7e_compress_block_params production{};
        };

        const Bc7Codec& bc7Codec() {
            static const Bc7Codec codec = [] {
                ispc::bc7e_compress_block_init();
                Bc7Codec value;
                constexpr bool perceptual = false;
                ispc::bc7e_compress_block_params_init_veryfast(
                    &value.iteration, perceptual);
                ispc::bc7e_compress_block_params_init_veryslow(
                    &value.production, perceptual);
                return value;
            }();
            return codec;
        }

        uint32_t toUnorm8(float value) noexcept {
            const float clamped = (std::min)((std::max)(value, 0.0f), 1.0f);
            return static_cast<uint32_t>(clamped * 255.0f + 0.5f);
        }

    } // namespace

    bool bc7EncoderSupported() noexcept {
        static const bool supported = detectAvx2Fma();
        return supported;
    }

    void encodeBc7BlockRows(const float* rgba, uint32_t width, uint32_t height,
        uint32_t firstBlockRow, uint32_t blockRows, Bc7EncodeEffort effort,
        std::span<std::byte> output) {
        if (!bc7EncoderSupported()) {
            throw std::runtime_error(
                "The BC7 texture encoder needs a CPU with AVX2 and FMA.");
        }
        const uint64_t blocksWide = (static_cast<uint64_t>(width) + 3u) / 4u;
        const uint64_t blocksHigh = (static_cast<uint64_t>(height) + 3u) / 4u;
        if (rgba == nullptr || width == 0 || height == 0 ||
            firstBlockRow > blocksHigh || blockRows > blocksHigh - firstBlockRow ||
            output.size() != blocksWide * blockRows * 16u) {
            throw std::out_of_range("BC7 block-row range or output is invalid.");
        }
        const Bc7Codec& codec = bc7Codec();
        const ispc::bc7e_compress_block_params& params =
            effort == Bc7EncodeEffort::Production ? codec.production : codec.iteration;

        std::vector<uint32_t> pixels(static_cast<size_t>(blocksWide) * 16u);
        for (uint32_t row = 0; row < blockRows; ++row) {
            const uint32_t blockY = firstBlockRow + row;
            for (uint32_t blockX = 0; blockX < blocksWide; ++blockX) {
                uint32_t* block = pixels.data() + static_cast<size_t>(blockX) * 16u;
                for (uint32_t y = 0; y < 4; ++y) {
                    const uint32_t sourceY = (std::min)(blockY * 4u + y, height - 1u);
                    for (uint32_t x = 0; x < 4; ++x) {
                        const uint32_t sourceX = (std::min)(blockX * 4u + x, width - 1u);
                        const float* pixel = rgba +
                            (static_cast<size_t>(sourceY) * width + sourceX) * 4u;
                        block[y * 4u + x] = toUnorm8(pixel[0]) |
                            (toUnorm8(pixel[1]) << 8) |
                            (toUnorm8(pixel[2]) << 16) |
                            (toUnorm8(pixel[3]) << 24);
                    }
                }
            }
            ispc::bc7e_compress_blocks(static_cast<uint32_t>(blocksWide),
                reinterpret_cast<uint64_t*>(output.data() +
                    static_cast<size_t>(row) * blocksWide * 16u),
                pixels.data(), &params);
        }
    }

} // namespace Iridium
