#pragma once

// LUT precision study for IridiumColorEval (M9c C3, lane L-precision; ADR-0018
// decision 7). Measures the interpolation error of engine ACES 2 output LUTs against
// direct evaluation for the SDR 100, HDR 460 and HDR 1000 configurations, over LUT
// sizes, shaper ranges and node formats, and characterises where the error lies.

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <string>

namespace Iridium::ColorEval {

    struct LutPrecisionOptions {
        uint64_t seed = 0;
        size_t randomSamples = 200000;   // dense shaper-space samples per configuration
        size_t edgeSamples = 200000;     // gamut-edge-targeted samples per configuration
        unsigned threads = 0;            // bake threads; 0 = hardware concurrency
        std::filesystem::path manifest;  // assets/benchmarks/m9c/color-manifest.v1.json
    };

    [[nodiscard]] nlohmann::ordered_json runLutPrecisionStudy(
        const LutPrecisionOptions& options);
    [[nodiscard]] std::string lutPrecisionMarkdown(const nlohmann::ordered_json& study);

} // namespace Iridium::ColorEval
