#pragma once

// Operator-under-test interface for IridiumColorEval (M9c C2, ADR-0018 decision 4).
//
// Tool-side only: this is not the runtime IOutputOperator (C4). An operator here is
// any function from exposed scene-linear ACEScg to display-linear absolute nits in
// the display's encoding primaries, plus the display condition it targets. The
// pinned ACES 2 LUTs plug in through the CPU tetrahedral sampler; the engine ACES 2
// (C3) plugs in with a direct `displayNits` function (makeEngineAces2Operator), and
// Iridium Neutral (C4) will too.

#include "renderer/color/Aces2.h"
#include "renderer/color/OutputOperator.h"
#include "renderer/color/AcesOutputLut.h"
#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace Iridium::ColorEval {

    using Color::Vec3;

    enum class DisplayTransfer : uint8_t {
        Srgb,     // piecewise sRGB, encoded 1.0 = relativeUnitNits
        St2084Pq, // SMPTE ST 2084, absolute
        Linear,   // linear, encoded 1.0 = relativeUnitNits
    };

    [[nodiscard]] inline const char* transferName(DisplayTransfer transfer) noexcept {
        switch (transfer) {
        case DisplayTransfer::Srgb: return "srgb";
        case DisplayTransfer::St2084Pq: return "st2084-pq";
        case DisplayTransfer::Linear: return "linear";
        }
        return "unknown";
    }

    struct DisplayCondition {
        std::string name;
        double peakNits = 1000.0;
        double referenceWhiteNits = 203.0;
        Color::ColorPrimaries limitingPrimaries = Color::Primaries::P3D65;
        Color::ColorPrimaries encodingPrimaries = Color::Primaries::Rec2020;
        DisplayTransfer transfer = DisplayTransfer::St2084Pq;
        // Display-linear nits represented by encoded 1.0 for relative transfers.
        double relativeUnitNits = 100.0;

        [[nodiscard]] bool isHdr() const noexcept {
            return transfer == DisplayTransfer::St2084Pq;
        }
    };

    // ADR-0018 reference condition: 1000-nit peak, P3-D65 limited, 203-nit reference
    // white, carried in Rec.2100 PQ.
    [[nodiscard]] inline DisplayCondition hdrReferenceCondition() {
        return { "hdr-1000nit-p3d65-rec2100pq", 1000.0, 203.0, Color::Primaries::P3D65,
            Color::Primaries::Rec2020, DisplayTransfer::St2084Pq, 1.0 };
    }

    // The reference condition at another peak (the owner's AW3225QF reports 460 nits
    // in its HDR 400 True Black mode): same gamut, encoding and reference white.
    [[nodiscard]] inline DisplayCondition hdrCondition(double peakNits) {
        DisplayCondition condition = hdrReferenceCondition();
        condition.peakNits = peakNits;
        condition.name = "hdr-" + std::to_string(static_cast<int>(std::lround(peakNits))) +
            "nit-p3d65-rec2100pq";
        return condition;
    }

    // Derived SDR condition: 100-nit Rec.709 sRGB; reference white = peak.
    [[nodiscard]] inline DisplayCondition sdrReferenceCondition() {
        return { "sdr-100nit-rec709-srgb", 100.0, 100.0, Color::Primaries::Rec709,
            Color::Primaries::Rec709, DisplayTransfer::Srgb, 100.0 };
    }

    [[nodiscard]] inline Vec3 encodeDisplay(const DisplayCondition& display,
        const Vec3& nits) noexcept {
        Vec3 encoded{};
        for (size_t c = 0; c < 3; ++c) {
            switch (display.transfer) {
            case DisplayTransfer::St2084Pq:
                encoded[c] = Color::encodeSt2084FromNits(nits[c]);
                break;
            case DisplayTransfer::Srgb:
                encoded[c] = Color::encodeSrgb(
                    std::clamp(nits[c] / display.relativeUnitNits, 0.0, 1.0));
                break;
            case DisplayTransfer::Linear:
                encoded[c] = nits[c] / display.relativeUnitNits;
                break;
            }
        }
        return encoded;
    }

    [[nodiscard]] inline Vec3 decodeDisplay(const DisplayCondition& display,
        const Vec3& encoded) noexcept {
        Vec3 nits{};
        for (size_t c = 0; c < 3; ++c) {
            switch (display.transfer) {
            case DisplayTransfer::St2084Pq:
                nits[c] = Color::decodeSt2084ToNits(encoded[c]);
                break;
            case DisplayTransfer::Srgb:
                nits[c] = Color::decodeSrgb(std::clamp(encoded[c], 0.0, 1.0)) *
                    display.relativeUnitNits;
                break;
            case DisplayTransfer::Linear:
                nits[c] = encoded[c] * display.relativeUnitNits;
                break;
            }
        }
        return nits;
    }

    struct EvalOperator {
        std::string name;
        std::string description;
        DisplayCondition display;
        // Display-linear absolute nits in display.encodingPrimaries from exposed
        // ACEScg. Optional when `encoded` is given (then derived by decoding).
        std::function<Vec3(const Vec3& exposedAcesCg)> displayNits;
        // The encoded signal an integer target would store. Optional when
        // `displayNits` is given (then derived by encoding).
        std::function<Vec3(const Vec3& exposedAcesCg)> encoded;

        [[nodiscard]] Vec3 evaluateNits(const Vec3& exposedAcesCg) const {
            return displayNits ? displayNits(exposedAcesCg)
                : decodeDisplay(display, encoded(exposedAcesCg));
        }

        [[nodiscard]] Vec3 evaluateEncoded(const Vec3& exposedAcesCg) const {
            return encoded ? encoded(exposedAcesCg)
                : encodeDisplay(display, displayNits(exposedAcesCg));
        }
    };

    // ColorScience primaries as the Aces2 (float) type.
    [[nodiscard]] inline Color::ColourPrimaries toAces2Primaries(
        const Color::ColorPrimaries& p) noexcept {
        const auto xy = [](const auto& c) {
            return Color::Chromaticity{ static_cast<float>(c.x), static_cast<float>(c.y) };
        };
        return { xy(p.red), xy(p.green), xy(p.blue), xy(p.white) };
    }

    // The engine ACES 2 evaluated directly (C3): display-linear in the encoding
    // primaries (1.0 = 100 nits) scaled to nits, negatives (float residue outside the
    // encoding gamut) as 0; the encoded signal is evaluateEncoded clamped to [0, 1],
    // what an integer target receives (the LUT sampler clamps the same way).
    [[nodiscard]] inline EvalOperator makeEngineAces2Operator(std::string name,
        std::string description,
        std::shared_ptr<const Color::Aces2OutputTransform> transform,
        Color::Aces2Encoding encoding, DisplayCondition display) {
        EvalOperator op;
        op.name = std::move(name);
        op.description = std::move(description);
        op.display = std::move(display);
        op.displayNits = [transform](const Vec3& acesCg) {
            const glm::vec3 linear = transform->evaluate({ static_cast<float>(acesCg[0]),
                static_cast<float>(acesCg[1]), static_cast<float>(acesCg[2]) });
            return Vec3{ 100.0 * std::max(0.0, static_cast<double>(linear.x)),
                100.0 * std::max(0.0, static_cast<double>(linear.y)),
                100.0 * std::max(0.0, static_cast<double>(linear.z)) };
        };
        op.encoded = [transform, encoding](const Vec3& acesCg) {
            const glm::vec3 e = transform->evaluateEncoded({ static_cast<float>(acesCg[0]),
                static_cast<float>(acesCg[1]), static_cast<float>(acesCg[2]) }, encoding);
            return Vec3{ std::clamp(static_cast<double>(e.x), 0.0, 1.0),
                std::clamp(static_cast<double>(e.y), 0.0, 1.0),
                std::clamp(static_cast<double>(e.z), 0.0, 1.0) };
        };
        return op;
    }

    // M9c C4: any production operator (Color::IOutputOperator) evaluated directly, as
    // makeEngineAces2Operator does for the engine ACES 2.
    [[nodiscard]] inline EvalOperator makeOutputOperatorEval(std::string name,
        std::string description, std::shared_ptr<const Color::IOutputOperator> op,
        Color::Aces2Encoding encoding, DisplayCondition display) {
        EvalOperator result;
        result.name = std::move(name);
        result.description = std::move(description);
        result.display = std::move(display);
        result.displayNits = [op](const Vec3& acesCg) {
            const glm::vec3 linear = op->evaluate({ static_cast<float>(acesCg[0]),
                static_cast<float>(acesCg[1]), static_cast<float>(acesCg[2]) });
            return Vec3{ 100.0 * std::max(0.0, static_cast<double>(linear.x)),
                100.0 * std::max(0.0, static_cast<double>(linear.y)),
                100.0 * std::max(0.0, static_cast<double>(linear.z)) };
        };
        result.encoded = [op, encoding](const Vec3& acesCg) {
            const glm::vec3 e = Color::encodeAces2Display(op->evaluate({
                static_cast<float>(acesCg[0]), static_cast<float>(acesCg[1]),
                static_cast<float>(acesCg[2]) }), encoding);
            return Vec3{ std::clamp(static_cast<double>(e.x), 0.0, 1.0),
                std::clamp(static_cast<double>(e.y), 0.0, 1.0),
                std::clamp(static_cast<double>(e.z), 0.0, 1.0) };
        };
        return result;
    }

    // Scene input of LUT node `index` on the log2-offset shaper (as BakeAces2Lut.py).
    [[nodiscard]] inline double lutShaperInverse(double coordinate, double minimumLog2,
        double maximumLog2) noexcept {
        const double offset = std::exp2(minimumLog2);
        const double span = std::log2(std::exp2(maximumLog2) + offset) - minimumLog2;
        return std::max(0.0, std::exp2(minimumLog2 + coordinate * span) - offset);
    }

    [[nodiscard]] inline double lutShaperForward(double value, double minimumLog2,
        double maximumLog2) noexcept {
        const double offset = std::exp2(minimumLog2);
        const double span = std::log2(std::exp2(maximumLog2) + offset) - minimumLog2;
        return std::clamp((std::log2(std::max(0.0, value) + offset) - minimumLog2) / span,
            0.0, 1.0);
    }

    [[nodiscard]] inline double lutNodeInput(const Color::AcesOutputLut& lut,
        uint32_t index) noexcept {
        return lutShaperInverse(static_cast<double>(index) / (lut.size - 1u),
            lut.minimumLog2, lut.maximumLog2);
    }

    // The pinned LUT through the engine's CPU tetrahedral sampler (the GPU path's twin).
    [[nodiscard]] inline EvalOperator makeLutOperator(std::string name,
        std::string description, std::shared_ptr<const Color::AcesOutputLut> lut,
        DisplayCondition display) {
        EvalOperator op;
        op.name = std::move(name);
        op.description = std::move(description);
        op.display = std::move(display);
        op.encoded = [lut](const Vec3& acesCg) {
            const auto e = Color::sampleAcesOutputLutEncoded(*lut,
                { static_cast<float>(acesCg[0]), static_cast<float>(acesCg[1]),
                  static_cast<float>(acesCg[2]) });
            return Vec3{ e[0], e[1], e[2] };
        };
        return op;
    }

    // Nearest-node lookup: exact at node inputs. Used as the smoke-check partner of
    // the LUT operator until a direct evaluator (C3) exists.
    [[nodiscard]] inline EvalOperator makeLutNodeOracle(std::string name,
        std::shared_ptr<const Color::AcesOutputLut> lut, DisplayCondition display) {
        EvalOperator op;
        op.name = std::move(name);
        op.description = "nearest LUT node, clamped to [0, 1] (exact only at node inputs)";
        op.display = std::move(display);
        op.encoded = [lut](const Vec3& acesCg) {
            uint32_t index[3]{};
            for (size_t c = 0; c < 3; ++c) {
                const double coordinate = lutShaperForward(acesCg[c], lut->minimumLog2,
                    lut->maximumLog2) * (lut->size - 1u);
                index[c] = static_cast<uint32_t>(std::lround(coordinate));
            }
            // The atlas layout the sampler reads (r across, g down, a tile per b).
            const size_t texel = Color::AcesOutputLut::texelIndex(lut->size,
                lut->tileColumns(), index[0], index[1], index[2]) * 4u;
            // Clamped to [0, 1] exactly as the tetrahedral sampler clamps its result.
            return Vec3{ std::clamp(static_cast<double>(lut->rgba32f[texel]), 0.0, 1.0),
                std::clamp(static_cast<double>(lut->rgba32f[texel + 1u]), 0.0, 1.0),
                std::clamp(static_cast<double>(lut->rgba32f[texel + 2u]), 0.0, 1.0) };
        };
        return op;
    }

} // namespace Iridium::ColorEval
