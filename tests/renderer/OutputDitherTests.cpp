// M9c C6: the final-output dither noise (OutputDither.h, the shaders' twin):
// triangular, unbiased, deterministic per frame, exact at black and white, and it
// turns a sub-code-step gradient into a code mix whose mean is the true value.
#include "renderer/color/OutputDither.h"

#include <cmath>
#include <iostream>
#include <string>

namespace {

    int g_failures = 0;
    void check(bool condition, const std::string& what) {
        if (!condition) { std::cerr << "FAIL: " << what << '\n'; ++g_failures; }
    }

    using namespace Iridium::Color;

    void distribution() {
        double sum = 0.0, sumSquares = 0.0, outer = 0.0, low = 1.0, high = -1.0;
        size_t n = 0;
        for (uint32_t y = 0; y < 256; ++y)
            for (uint32_t x = 0; x < 256; ++x) {
                const glm::vec3 d = ditherTpdf({ x, y }, 7);
                for (int c = 0; c < 3; ++c) {
                    sum += d[c];
                    sumSquares += d[c] * d[c];
                    if (std::fabs(d[c]) > 0.5) outer += 1.0;
                    low = std::min(low, static_cast<double>(d[c]));
                    high = std::max(high, static_cast<double>(d[c]));
                    ++n;
                }
            }
        const double mean = sum / n;
        const double variance = sumSquares / n - mean * mean;
        check(low > -1.0 && high < 1.0, "range (-1, 1)");
        check(std::fabs(mean) < 0.005, "unbiased (mean " + std::to_string(mean) + ")");
        check(std::fabs(variance - 1.0 / 6.0) < 0.01, "triangular variance 1/6 (" +
            std::to_string(variance) + ")");
        check(std::fabs(outer / n - 0.25) < 0.01, "triangular tails P(|x| > 0.5) = 1/4 (" +
            std::to_string(outer / n) + ")");
        // The three channels come from one PCG3D call: they must stay uncorrelated.
        double rg = 0.0, gb = 0.0, rb = 0.0;
        size_t m = 0;
        for (uint32_t y = 0; y < 256; ++y)
            for (uint32_t x = 0; x < 256; ++x) {
                const glm::vec3 d = ditherTpdf({ x, y }, 23);
                rg += d.x * d.y; gb += d.y * d.z; rb += d.x * d.z; ++m;
            }
        const double scale = 1.0 / (m / 6.0);   // correlation = E[xy] / variance
        check(std::fabs(rg * scale) < 0.02 && std::fabs(gb * scale) < 0.02 &&
            std::fabs(rb * scale) < 0.02, "channels uncorrelated (" + std::to_string(rg * scale) +
            ", " + std::to_string(gb * scale) + ", " + std::to_string(rb * scale) + ")");
    }

    void deterministic() {
        check(ditherTpdf({ 100, 200 }, 5) == ditherTpdf({ 100, 200 }, 5), "same pixel and frame");
        check(ditherTpdf({ 100, 200 }, 5) == ditherTpdf({ 100, 200 }, 69), "frame wraps at 64");
        int same = 0;
        for (uint32_t x = 0; x < 64; ++x)
            if (ditherTpdf({ x, 3 }, 1) == ditherTpdf({ x, 3 }, 2)) ++same;
        check(same == 0, "a new frame moves the pattern");
        const glm::vec3 d = ditherTpdf({ 9, 9 }, 0);
        check(d.x != d.y && d.y != d.z, "channels decorrelated");
    }

    void codes() {
        // Exact black and white are never dithered.
        int moved = 0;
        for (uint32_t x = 0; x < 4096; ++x) {
            const glm::vec3 a = ditherCodes(glm::vec3(0.0f, 1.0f, 0.0f), 255.0f, 1.0f, { x, 1 }, 3);
            if (a != glm::vec3(0.0f, 1.0f, 0.0f)) ++moved;
        }
        check(moved == 0, "black and white stay exact");
        // A value between two codes: the stored codes' mean is the value (no bias),
        // and the codes span at most one step either side.
        for (const float steps : { 255.0f, 1023.0f }) {
            for (const float fraction : { 0.1f, 0.37f, 0.5f, 0.83f }) {
                const float value = (100.0f + fraction) / steps;
                double sum = 0.0;
                int lowest = 1 << 20, highest = -1;
                for (uint32_t y = 0; y < 128; ++y)
                    for (uint32_t x = 0; x < 128; ++x) {
                        const int code = static_cast<int>(std::lround(
                            ditherCodes(glm::vec3(value), steps, 1.0f, { x, y }, 11).x * steps));
                        sum += code;
                        lowest = std::min(lowest, code);
                        highest = std::max(highest, code);
                    }
                const double mean = sum / (128.0 * 128.0);
                check(std::fabs(mean - (100.0 + fraction)) < 0.02,
                    "mean code preserved at " + std::to_string(steps) + " steps, fraction " +
                        std::to_string(fraction) + " (" + std::to_string(mean) + ")");
                check(lowest >= 99 && highest <= 102, "within one step");
            }
        }
        // Strength 0 is exact.
        check(ditherCodes(glm::vec3(0.4f), 255.0f, 0.0f, { 1, 2 }, 3) == glm::vec3(0.4f), "strength 0");
    }

} // namespace

int main() {
    distribution();
    deterministic();
    codes();
    std::cout << (g_failures == 0 ? "[PASS]" : "[FAIL]") << " output dither (" << g_failures
        << " failures)\n";
    return g_failures == 0 ? 0 : 1;
}
