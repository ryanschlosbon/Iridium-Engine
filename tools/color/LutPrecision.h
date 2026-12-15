#pragma once

// Engine ACES 2 output LUTs for the colour-evaluation set (M9c C3, lane L-precision;
// ADR-0018 decision 7, "LUT precision at the gamut edge").
//
// Tool- and test-side only. Shared by IridiumColorEval (LutPrecisionStudy.cpp) and
// tests/renderer/ColorEvaluationTests.cpp:
//  - the engine's display configurations, with the parameters OutputLutService uses;
//  - a bake that reproduces OutputLutService's node values and tiled layout for any
//    size and log2 shaper range (the size-128, [2^-10, 2^16] case is byte-identical
//    to OutputLutService::bakeNow; ColorEvaluationTests proves it);
//  - an on-demand tetrahedral sampler that evaluates only the four nodes a sample
//    touches, bit-identical to baking the LUT and calling
//    Color::sampleAcesOutputLutEncoded (the GPU path's CPU twin).

#include "renderer/color/Aces2.h"
#include "renderer/color/AcesOutputLut.h"
#include "renderer/color/OutputOperator.h"
#include "renderer/color/SceneColor.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace Iridium::ColorEval {

    // The engine's generated-LUT shaper (OutputLutService.cpp).
    inline constexpr uint32_t EngineLutSize = 128;
    inline constexpr float EngineLutMinimumLog2 = -10.0f;
    inline constexpr float EngineLutMaximumLog2 = 16.0f;

    struct EngineAces2Config {
        std::string key;   // "hdr1000", "hdr460", "sdr100"
        Color::Aces2DisplayParameters parameters;
        Color::Aces2Encoding encoding = Color::Aces2Encoding::SrgbPiecewise;
        bool hdr = false;
    };

    // OutputLutService parametersOf(): HDR = peak, P3-D65 limiting, Rec.2020 encoding,
    // ST 2084; SDR = 100 nits, Rec.709 limiting and encoding, sRGB piecewise.
    [[nodiscard]] inline EngineAces2Config engineHdrConfig(float peakNits) {
        EngineAces2Config config;
        config.key = "hdr" + std::to_string(static_cast<int>(std::lround(peakNits)));
        config.parameters.peakLuminanceNits = peakNits;
        config.parameters.limitingPrimaries = Color::Aces2Gamut::P3D65;
        config.parameters.encodingPrimaries = Color::Aces2Gamut::Rec2020;
        config.encoding = Color::Aces2Encoding::St2084Pq;
        config.hdr = true;
        return config;
    }

    [[nodiscard]] inline EngineAces2Config engineSdrConfig() {
        EngineAces2Config config;
        config.key = "sdr100";
        config.parameters.peakLuminanceNits = 100.0f;
        config.parameters.limitingPrimaries = Color::Aces2Gamut::Rec709;
        config.parameters.encodingPrimaries = Color::Aces2Gamut::Rec709;
        config.encoding = Color::Aces2Encoding::SrgbPiecewise;
        config.hdr = false;
        return config;
    }

    struct LutShape {
        uint32_t size = EngineLutSize;
        float minimumLog2 = EngineLutMinimumLog2;
        float maximumLog2 = EngineLutMaximumLog2;
    };

    // Input of node `index` on one axis, exactly as OutputLutService::shaperAxis
    // (double, rounded to float).
    [[nodiscard]] inline float lutAxisValue(uint32_t index, const LutShape& shape) noexcept {
        const double log2Value = shape.minimumLog2 +
            (static_cast<double>(index) / (shape.size - 1)) *
            (static_cast<double>(shape.maximumLog2) - shape.minimumLog2);
        return static_cast<float>(std::exp2(log2Value) - std::exp2(
            static_cast<double>(shape.minimumLog2)));
    }

    [[nodiscard]] inline std::vector<float> lutAxis(const LutShape& shape) {
        std::vector<float> axis(shape.size);
        for (uint32_t i = 0; i < shape.size; ++i) axis[i] = lutAxisValue(i, shape);
        return axis;
    }

    // OutputLutService's bake for any shape and any encoded evaluation: node (x, y, z)
    // at its atlas texel (Color::AcesOutputLut::texelIndex) holds
    // evaluateEncoded(axis[x], axis[y], axis[z]) and alpha 1. Slices are split across
    // `threads` std::threads; each node is independent, so the result does not
    // depend on the thread count.
    template <class EvaluateEncoded>
    [[nodiscard]] Color::AcesOutputLut bakeLut(const EvaluateEncoded& evaluateEncoded,
        const LutShape& shape, unsigned threads = 0) {
        Color::AcesOutputLut lut;
        lut.size = shape.size;
        lut.minimumLog2 = shape.minimumLog2;
        lut.maximumLog2 = shape.maximumLog2;
        const size_t n = shape.size;
        const uint32_t columns = lut.tileColumns();
        lut.rgba32f.resize(n * n * n * 4u);
        const std::vector<float> axis = lutAxis(shape);
        const auto bakeSlices = [&](uint32_t first, uint32_t step) {
            for (uint32_t y = first; y < shape.size; y += step) {
                for (uint32_t z = 0; z < shape.size; ++z) {
                    for (uint32_t x = 0; x < shape.size; ++x) {
                        const glm::vec3 e = evaluateEncoded(
                            glm::vec3{ axis[x], axis[y], axis[z] });
                        const size_t texel = Color::AcesOutputLut::texelIndex(
                            shape.size, columns, x, y, z) * 4u;
                        lut.rgba32f[texel + 0] = e.x;
                        lut.rgba32f[texel + 1] = e.y;
                        lut.rgba32f[texel + 2] = e.z;
                        lut.rgba32f[texel + 3] = 1.0f;
                    }
                }
            }
        };
        if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
        threads = std::min(threads, shape.size);
        if (threads <= 1) {
            bakeSlices(0, 1);
            return lut;
        }
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (uint32_t t = 0; t < threads; ++t) workers.emplace_back(bakeSlices, t, threads);
        for (std::thread& worker : workers) worker.join();
        return lut;
    }

    [[nodiscard]] inline Color::AcesOutputLut bakeEngineLut(
        const Color::Aces2OutputTransform& transform, Color::Aces2Encoding encoding,
        const LutShape& shape, unsigned threads = 0) {
        return bakeLut([&](glm::vec3 acesCg) {
            return transform.evaluateEncoded(acesCg, encoding);
        }, shape, threads);
    }

    // M9c C4: any production operator (Color::IOutputOperator), encoded as the engine.
    [[nodiscard]] inline Color::AcesOutputLut bakeOperatorLut(
        const Color::IOutputOperator& op, Color::Aces2Encoding encoding,
        const LutShape& shape, unsigned threads = 0) {
        return bakeLut([&](glm::vec3 acesCg) {
            return Color::encodeAces2Display(op.evaluate(acesCg), encoding);
        }, shape, threads);
    }

    // Rounds every node to IEEE half precision (an RGBA16F texture; GLM rounds to
    // nearest even), in place.
    inline void quantiseLutToHalf(Color::AcesOutputLut& lut) {
        for (float& value : lut.rgba32f) {
            value = glm::unpackHalf1x16(glm::packHalf1x16(value));
        }
    }

    // The direct (unbaked) encoded value as an integer target receives it from the
    // LUT path: evaluateEncoded clamped to [0, 1], as the sampler clamps its result.
    [[nodiscard]] inline std::array<float, 3> directEncodedClamped(
        const Color::Aces2OutputTransform& transform, Color::Aces2Encoding encoding,
        std::array<float, 3> acesCg) noexcept {
        const glm::vec3 e = transform.evaluateEncoded({ acesCg[0], acesCg[1], acesCg[2] },
            encoding);
        return { std::clamp(e.x, 0.0f, 1.0f), std::clamp(e.y, 0.0f, 1.0f),
            std::clamp(e.z, 0.0f, 1.0f) };
    }

    // Tetrahedral interpolation with the arithmetic of sampleAcesOutputLutEncoded
    // (same coordinate maths, weight order and accumulation), reading nodes through
    // `node(x, y, z)`. With node = the baked texel it is that sampler.
    template <typename NodeFn>
    [[nodiscard]] std::array<float, 3> sampleTetrahedralLog2(const LutShape& shape,
        std::array<float, 3> sceneAcesCg, NodeFn&& node) noexcept {
        std::array<uint32_t, 3> lower{};
        std::array<uint32_t, 3> upper{};
        std::array<float, 3> fraction{};
        const float offset = std::exp2(shape.minimumLog2);
        const float logRange = std::log2(std::exp2(shape.maximumLog2) + offset) -
            shape.minimumLog2;
        for (size_t channel = 0; channel < 3; ++channel) {
            float value = sceneAcesCg[channel];
            if (std::isnan(value) || value < 0.0f) value = 0.0f;
            if (std::isinf(value)) value = value > 0.0f
                ? std::exp2(shape.maximumLog2) - offset : 0.0f;
            const float coordinate = std::clamp(
                (std::log2(value + offset) - shape.minimumLog2) / logRange,
                0.0f, 1.0f) * static_cast<float>(shape.size - 1u);
            lower[channel] = static_cast<uint32_t>(std::floor(coordinate));
            upper[channel] = std::min(lower[channel] + 1u, shape.size - 1u);
            fraction[channel] = coordinate - static_cast<float>(lower[channel]);
        }
        std::array<float, 3> result{};
        const auto add = [&](uint32_t x, uint32_t y, uint32_t z, float weight) {
            const std::array<float, 3> value = node(x, y, z);
            for (size_t channel = 0; channel < 3; ++channel) {
                result[channel] += value[channel] * weight;
            }
        };
        const float r = fraction[0];
        const float g = fraction[1];
        const float b = fraction[2];
        if (r >= g) {
            if (g >= b) {
                add(lower[0], lower[1], lower[2], 1.0f - r);
                add(upper[0], lower[1], lower[2], r - g);
                add(upper[0], upper[1], lower[2], g - b);
                add(upper[0], upper[1], upper[2], b);
            }
            else if (r >= b) {
                add(lower[0], lower[1], lower[2], 1.0f - r);
                add(upper[0], lower[1], lower[2], r - b);
                add(upper[0], lower[1], upper[2], b - g);
                add(upper[0], upper[1], upper[2], g);
            }
            else {
                add(lower[0], lower[1], lower[2], 1.0f - b);
                add(lower[0], lower[1], upper[2], b - r);
                add(upper[0], lower[1], upper[2], r - g);
                add(upper[0], upper[1], upper[2], g);
            }
        }
        else if (b >= g) {
            add(lower[0], lower[1], lower[2], 1.0f - b);
            add(lower[0], lower[1], upper[2], b - g);
            add(lower[0], upper[1], upper[2], g - r);
            add(upper[0], upper[1], upper[2], r);
        }
        else if (b >= r) {
            add(lower[0], lower[1], lower[2], 1.0f - g);
            add(lower[0], upper[1], lower[2], g - b);
            add(lower[0], upper[1], upper[2], b - r);
            add(upper[0], upper[1], upper[2], r);
        }
        else {
            add(lower[0], lower[1], lower[2], 1.0f - g);
            add(lower[0], upper[1], lower[2], g - r);
            add(upper[0], upper[1], lower[2], r - b);
            add(upper[0], upper[1], upper[2], b);
        }
        for (float& channel : result) channel = std::clamp(channel, 0.0f, 1.0f);
        return result;
    }

    // The baked-LUT result for one input without baking: the four touched nodes are
    // evaluated directly (bit-identical to bakeEngineLut + sampleAcesOutputLutEncoded).
    [[nodiscard]] inline std::array<float, 3> sampleEngineLutOnDemand(
        const Color::Aces2OutputTransform& transform, Color::Aces2Encoding encoding,
        const LutShape& shape, std::array<float, 3> sceneAcesCg) noexcept {
        return sampleTetrahedralLog2(shape, sceneAcesCg,
            [&](uint32_t x, uint32_t y, uint32_t z) {
                const glm::vec3 e = transform.evaluateEncoded({ lutAxisValue(x, shape),
                    lutAxisValue(y, shape), lutAxisValue(z, shape) }, encoding);
                return std::array<float, 3>{ e.x, e.y, e.z };
            });
    }

    // Inverse of the engine's display encodings (Aces2.cpp), to display-linear nits
    // (1.0 encoded linear = 100 nits) in the encoding primaries. Exact inverses of the
    // encoders, in double, so LUT and direct values decode identically.
    [[nodiscard]] inline double decodeAces2SrgbToNits(double encoded) noexcept {
        constexpr double slope = 12.923210180787857;
        constexpr double breakEncoded = 0.0030399346397784323 * slope;
        if (!(encoded > 0.0)) return 0.0;
        if (encoded <= breakEncoded) return 100.0 * encoded / slope;
        return 100.0 * std::pow((encoded + 0.055) / 1.055, 2.4);
    }

    [[nodiscard]] inline double decodeAces2EncodedToNits(double encoded,
        Color::Aces2Encoding encoding) noexcept {
        if (encoding == Color::Aces2Encoding::St2084Pq) {
            return Color::decodeSt2084ToNits(std::clamp(encoded, 0.0, 1.0));
        }
        return decodeAces2SrgbToNits(std::clamp(encoded, 0.0, 1.0));
    }

} // namespace Iridium::ColorEval
