// M9c C3: probes the engine ACES 2 at given LUT nodes and along lines through them
// (investigating nodes that collapse to black). Diagnostic tool, not a test.
//
//   IridiumAces2Probe --profile sdr|hdr --node R G B [--node ...] [--line STEPS]
#include "renderer/color/Aces2.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
    float shaperInverse(float coordinate) {
        // assets/color/*.json: log2 offset shaper over [2^-10, 2^16].
        constexpr float MinimumLog2 = -10.0f;
        constexpr float MaximumLog2 = 16.0f;
        const float log2Value = MinimumLog2 + coordinate * (MaximumLog2 - MinimumLog2);
        return std::exp2(log2Value) - std::exp2(MinimumLog2);
    }
}

int main(int argc, char** argv) {
    using namespace Iridium::Color;
    bool hdr = false;
    int lineSteps = 0;
    std::vector<std::array<int, 3>> nodes;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--profile" && i + 1 < argc) hdr = std::string(argv[++i]) == "hdr";
        else if (option == "--node" && i + 3 < argc) {
            nodes.push_back({ std::atoi(argv[i + 1]), std::atoi(argv[i + 2]),
                std::atoi(argv[i + 3]) });
            i += 3;
        }
        else if (option == "--line" && i + 1 < argc) lineSteps = std::atoi(argv[++i]);
    }
    Aces2DisplayParameters parameters{};
    if (hdr) {
        parameters.peakLuminanceNits = 1000.0f;
        parameters.limitingPrimaries = Aces2Gamut::P3D65;
        parameters.encodingPrimaries = Aces2Gamut::Rec2020;
    }
    const Aces2OutputTransform transform(parameters);
    const Aces2Encoding encoding = hdr ? Aces2Encoding::St2084Pq : Aces2Encoding::SrgbPiecewise;
    for (const auto& node : nodes) {
        const glm::vec3 input(shaperInverse(node[0] / 127.0f),
            shaperInverse(node[1] / 127.0f), shaperInverse(node[2] / 127.0f));
        const glm::vec3 linear = transform.evaluate(input);
        const glm::vec3 encoded = transform.evaluateEncoded(input, encoding);
        std::printf("node (%d,%d,%d) in (%.4f, %.4f, %.4f) linear (%.6g, %.6g, %.6g) encoded (%.6g, %.6g, %.6g)\n",
            node[0], node[1], node[2], input.x, input.y, input.z, linear.x, linear.y,
            linear.z, encoded.x, encoded.y, encoded.z);
        // Along the exposure line through this input (scale 0.25x .. 4x) and along the
        // node's chroma line toward its grey (same luminance-ish), report where the
        // output collapses.
        for (int step = 0; step <= lineSteps; ++step) {
            const float t = lineSteps ? static_cast<float>(step) / lineSteps : 0.0f;
            const float scale = std::exp2(-2.0f + 4.0f * t);
            const glm::vec3 scaled = input * scale;
            const glm::vec3 out = transform.evaluate(scaled);
            std::printf("   x%-7.4f in (%.4f, %.4f, %.4f) -> (%.6g, %.6g, %.6g)\n", scale,
                scaled.x, scaled.y, scaled.z, out.x, out.y, out.z);
        }
    }
    return 0;
}
