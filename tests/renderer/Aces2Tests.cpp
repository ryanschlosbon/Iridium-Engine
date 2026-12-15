// Engine-owned ACES 2 output transform (M9c C3, L-aces2): oracle agreement with the
// pinned Academy/OCIO LUTs on a node lattice, reference vectors, display-peak
// sweeps, hostile inputs, determinism and concurrent evaluation. The full 2x128^3
// node comparison is tools/color/CompareAces2Oracle.cpp (IridiumAces2Oracle).

#include "renderer/color/Aces2.h"
#include "renderer/color/AcesOutputLut.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <random>
#include <thread>
#include <vector>

namespace {

    using namespace Iridium::Color;

    int g_failures = 0;

    void check(bool condition, const char* what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++g_failures;
        }
    }

    bool finite(glm::vec3 v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    Aces2DisplayParameters sdrParameters() {
        return { 100.0f, Aces2Gamut::Rec709, Aces2Gamut::Rec709 };
    }

    Aces2DisplayParameters hdrParameters(float peak) {
        return { peak, Aces2Gamut::P3D65, Aces2Gamut::Rec2020 };
    }

    // The Academy/OCIO behaviour at the gamut edge, for oracle comparisons.
    Aces2DisplayParameters academyExact(Aces2DisplayParameters parameters) {
        parameters.academyExactGamutEdge = true;
        return parameters;
    }

    double shaperInverse(double coordinate, double minimumLog2, double maximumLog2) {
        const double offset = std::pow(2.0, minimumLog2);
        const double span = std::log2(std::pow(2.0, maximumLog2) + offset) - minimumLog2;
        return std::max(0.0, std::pow(2.0, minimumLog2 + coordinate * span) - offset);
    }

    // Lattice of every third node plus the last, so the endpoints, the neutral axis
    // and the beyond-clamp corner are covered (44^3 nodes per profile).
    void oracleLattice(const char* file, const Aces2OutputTransform& transform,
        Aces2Encoding encoding, double maxTolerance, double p99Tolerance) {
        const AcesOutputLut lut = loadAcesOutputLut(
            std::filesystem::path(PROJECT_ROOT_DIR) / "assets/color" / file);
        std::vector<uint32_t> indices;
        for (uint32_t i = 0; i < lut.size; i += 3) indices.push_back(i);
        if (indices.back() != lut.size - 1) indices.push_back(lut.size - 1);
        std::vector<float> axis(lut.size);
        for (uint32_t i = 0; i < lut.size; ++i) {
            axis[i] = static_cast<float>(shaperInverse(static_cast<double>(i) /
                (lut.size - 1), lut.minimumLog2, lut.maximumLog2));
        }
        std::vector<float> errors;
        uint32_t singularities = 0;
        errors.reserve(indices.size() * indices.size() * indices.size() * 3);
        for (const uint32_t y : indices) {
            for (const uint32_t z : indices) {
                for (const uint32_t x : indices) {
                    const size_t node = ((static_cast<size_t>(y) * lut.size + z) *
                        lut.size + x) * 4;
                    const glm::vec3 ours = transform.evaluateEncoded(
                        { axis[x], axis[y], axis[z] }, encoding);
                    // M9c C3: the reference collapses to exact black (NaN) where the
                    // tone scale lands exactly on the peak with a trace of M; the
                    // engine resolves those to white. Check them, then skip them.
                    const glm::vec3 oracle{ lut.rgba32f[node], lut.rgba32f[node + 1],
                        lut.rgba32f[node + 2] };
                    if (oracle == glm::vec3(0.0f) &&
                        std::max({ axis[x], axis[y], axis[z] }) > 1.0f) {
                        ++singularities;
                        check(finite(ours) && ours.x > 0.99f && ours.y > 0.99f &&
                            ours.z > 0.99f, "reference singularity resolved to white");
                        continue;
                    }
                    for (int c = 0; c < 3; ++c) {
                        errors.push_back(std::isfinite(ours[c])
                            ? std::abs(ours[c] - lut.rgba32f[node + c]) : 1.0f);
                    }
                }
            }
        }
        std::sort(errors.begin(), errors.end());
        const double maximum = errors.back();
        const double p99 = errors[static_cast<size_t>(0.99 * (errors.size() - 1))];
        std::cout << "  " << file << ": lattice " << indices.size() << "^3, max "
            << maximum << ", p99 " << p99 << ", reference singularities "
            << singularities << '\n';
        check(maximum <= maxTolerance, "oracle lattice max error within tolerance");
        check(p99 <= p99Tolerance, "oracle lattice p99 error within tolerance");
    }

    struct Vector {
        glm::vec3 input;
        glm::vec3 expected;
    };

    // Direct OCIO 2.4.2 evaluations recorded in the pinned LUT sidecars.
    void referenceVectors() {
        const Aces2OutputTransform sdr(academyExact(sdrParameters()));
        const std::array sdrVectors{
            Vector{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f } },
            Vector{ { 0.18f, 0.18f, 0.18f }, { 0.3491874f, 0.3491881f, 0.3491878f } },
            Vector{ { 1.0f, 1.0f, 1.0f }, { 0.7066830f, 0.7066836f, 0.7066833f } },
            Vector{ { 4.0f, 4.0f, 4.0f }, { 0.8998693f, 0.8998691f, 0.8998693f } },
            Vector{ { 1.0f, 0.0f, 0.0f }, { 0.8771549f, 0.0f, 0.0402514f } },
            Vector{ { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.7144404f, 0.2748624f } },
            Vector{ { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.2105445f, 0.6467322f } },
        };
        for (const Vector& v : sdrVectors) {
            const glm::vec3 actual = sdr.evaluateEncoded(v.input, Aces2Encoding::SrgbPiecewise);
            for (int c = 0; c < 3; ++c) {
                if (std::abs(actual[c] - v.expected[c]) > 2e-5f) {
                    std::cerr << "SDR vector (" << v.input.x << ", " << v.input.y << ", "
                        << v.input.z << ") channel " << c << ": " << actual[c]
                        << " expected " << v.expected[c] << '\n';
                    check(false, "SDR reference vector");
                }
            }
        }
        const Aces2OutputTransform hdr(academyExact(hdrParameters(1000.0f)));
        const std::array hdrVectors{
            Vector{ { 0.0f, 0.0f, 0.0f }, { 7.309427e-07f, 7.309427e-07f, 7.309427e-07f } },
            Vector{ { 0.18f, 0.18f, 0.18f }, { 0.32983688f, 0.32983717f, 0.32983705f } },
            Vector{ { 1.0f, 1.0f, 1.0f }, { 0.51447237f, 0.51447266f, 0.51447254f } },
            Vector{ { 4.0f, 4.0f, 4.0f }, { 0.63980043f, 0.63980049f, 0.63980049f } },
            Vector{ { 1.0f, 0.0f, 0.0f }, { 0.49310714f, 0.25107059f, 0.13869348f } },
            Vector{ { 0.0f, 1.0f, 0.0f }, { 0.35394207f, 0.49764952f, 0.28495893f } },
            Vector{ { 0.0f, 0.0f, 1.0f }, { 0.21925898f, 0.23239051f, 0.44679290f } },
        };
        for (const Vector& v : hdrVectors) {
            const glm::vec3 actual = hdr.evaluateEncoded(v.input, Aces2Encoding::St2084Pq);
            for (int c = 0; c < 3; ++c) {
                if (std::abs(actual[c] - v.expected[c]) > 1e-5f) {
                    std::cerr << "HDR vector (" << v.input.x << ", " << v.input.y << ", "
                        << v.input.z << ") channel " << c << ": " << actual[c]
                        << " expected " << v.expected[c] << '\n';
                    check(false, "HDR reference vector");
                }
            }
        }
    }

    // Neutral ramps at several peaks: finite, monotonic, neutral, bounded by peak.
    void peakSweep() {
        const std::array<float, 8> peaks{ 100.0f, 300.0f, 600.0f, 1000.0f, 1600.0f,
            2000.0f, 4000.0f, 10000.0f };
        std::array<float, 8> midGrey{};
        std::array<float, 8> diffuseWhite{};
        for (size_t p = 0; p < peaks.size(); ++p) {
            const float peak = peaks[p];
            const Aces2OutputTransform transform(peak == 100.0f ? sdrParameters()
                : hdrParameters(peak));
            const float outputLimit = peak / 100.0f;
            float previous = -1.0f;
            bool monotonic = true;
            bool neutral = true;
            bool bounded = true;
            bool allFinite = true;
            for (int i = 0; i <= 4000; ++i) {
                const float x = std::exp2(-20.0f + 40.0f * static_cast<float>(i) / 4000.0f);
                const glm::vec3 out = transform.evaluate({ x, x, x });
                allFinite = allFinite && finite(out);
                const float hi = std::max({ out.x, out.y, out.z });
                const float lo = std::min({ out.x, out.y, out.z });
                neutral = neutral && (hi - lo) <= 1e-4f * std::max(hi, 1e-3f);
                bounded = bounded && lo >= 0.0f && hi <= outputLimit * 1.0001f;
                monotonic = monotonic && out.y >= previous;
                previous = out.y;
            }
            const glm::vec3 grey = transform.evaluate({ 0.18f, 0.18f, 0.18f });
            const glm::vec3 white = transform.evaluate({ 1.0f, 1.0f, 1.0f });
            midGrey[p] = grey.y;
            diffuseWhite[p] = white.y;
            const glm::vec3 top = transform.evaluate({ 1e6f, 1e6f, 1e6f });
            std::cout << "  peak " << peak << ": 0.18 -> " << grey.y * 100.0f
                << " nits, 1.0 -> " << white.y * 100.0f << " nits, clamp -> "
                << top.y * 100.0f << " nits, limitJ "
                << transform.summary().limitJMax << ", search range ["
                << transform.summary().hueSearchRange[0] << ", "
                << transform.summary().hueSearchRange[1] << "]\n";
            check(allFinite, "neutral ramp finite");
            check(monotonic, "neutral ramp monotonic");
            check(neutral, "neutral ramp stays neutral");
            check(bounded, "neutral ramp within [0, peak]");
            check(top.y > 0.9f * outputLimit, "clamped highlights approach peak");
            check(transform.evaluate({ 0.0f, 0.0f, 0.0f }) == glm::vec3(0.0f),
                "black maps to black");
        }
        for (size_t p = 1; p < peaks.size(); ++p) {
            check(midGrey[p] >= midGrey[p - 1], "mid grey rises with peak");
            check(diffuseWhite[p] >= diffuseWhite[p - 1], "diffuse white rises with peak");
        }
    }

    // Dense random and hostile inputs at several peaks and gamuts: never NaN/Inf.
    void robustness() {
        const std::array parameters{
            sdrParameters(),
            hdrParameters(600.0f),
            hdrParameters(1000.0f),
            hdrParameters(1600.0f),
            hdrParameters(4000.0f),
            hdrParameters(10000.0f),
            Aces2DisplayParameters{ 1000.0f, Aces2Gamut::Rec2020, Aces2Gamut::Rec2020 },
            Aces2DisplayParameters{ 100.0f, Aces2Gamut::P3D60, Aces2Gamut::P3D65, true },
            Aces2DisplayParameters{ 48.0f, Aces2Gamut::P3D65, Aces2Gamut::P3D65 },
        };
        constexpr float inf = std::numeric_limits<float>::infinity();
        constexpr float nan = std::numeric_limits<float>::quiet_NaN();
        constexpr float maxFloat = std::numeric_limits<float>::max();
        constexpr float denormal = std::numeric_limits<float>::denorm_min();
        const std::array<glm::vec3, 14> hostile{
            glm::vec3{ nan, nan, nan }, glm::vec3{ inf, inf, inf },
            glm::vec3{ -inf, -inf, -inf }, glm::vec3{ inf, 0.0f, -inf },
            glm::vec3{ nan, 1.0f, inf }, glm::vec3{ -1.0f, -1.0f, -1.0f },
            glm::vec3{ -1.0f, 2.0f, 0.5f }, glm::vec3{ 1e30f, 0.0f, 0.0f },
            glm::vec3{ maxFloat, maxFloat, maxFloat }, glm::vec3{ denormal, 0.0f, 0.0f },
            glm::vec3{ denormal, denormal, denormal }, glm::vec3{ 0.0f, 0.0f, 1e-30f },
            glm::vec3{ -0.0f, -0.0f, -0.0f }, glm::vec3{ 65504.0f, 0.0f, 65504.0f },
        };
        std::mt19937 rng(0x1A2CE520u);
        std::uniform_real_distribution<float> exponent(-24.0f, 20.0f);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        for (const Aces2DisplayParameters& p : parameters) {
            const Aces2OutputTransform transform(p);
            const float outputLimit = transform.parameters().peakLuminanceNits / 100.0f;
            bool ok = true;
            bool bounded = true;
            for (const glm::vec3& v : hostile) {
                const glm::vec3 out = transform.evaluate(v);
                ok = ok && finite(out);
                ok = ok && finite(transform.evaluateEncoded(v, Aces2Encoding::St2084Pq));
                ok = ok && finite(transform.evaluateEncoded(v, Aces2Encoding::SrgbPiecewise));
            }
            for (int i = 0; i < 200000; ++i) {
                glm::vec3 v{};
                for (int c = 0; c < 3; ++c) {
                    const float magnitude = std::exp2(exponent(rng));
                    v[c] = unit(rng) < 0.1f ? 0.0f : magnitude;
                    if (unit(rng) < 0.03f) v[c] = -v[c];
                }
                const glm::vec3 out = transform.evaluate(v);
                ok = ok && finite(out);
                // P3 reds sit marginally outside Rec.2020 (blue ~ -0.12% of red).
                bounded = bounded && std::min({ out.x, out.y, out.z }) >= -0.01f * outputLimit &&
                    std::max({ out.x, out.y, out.z }) <= 1.05f * outputLimit;
            }
            check(ok, "random and hostile inputs stay finite");
            check(bounded, "random inputs stay within the display range");
        }
    }

    void determinismAndConcurrency() {
        const Aces2OutputTransform a(hdrParameters(1000.0f));
        const Aces2OutputTransform b(hdrParameters(1000.0f));
        const Aces2OutputTransform copy = a;
        std::vector<glm::vec3> inputs(20000);
        std::mt19937 rng(7u);
        std::uniform_real_distribution<float> exponent(-12.0f, 12.0f);
        for (glm::vec3& v : inputs) {
            v = { std::exp2(exponent(rng)), std::exp2(exponent(rng)), std::exp2(exponent(rng)) };
        }
        std::vector<glm::vec3> reference(inputs.size());
        bool identical = true;
        for (size_t i = 0; i < inputs.size(); ++i) {
            reference[i] = a.evaluate(inputs[i]);
            const glm::vec3 other = b.evaluate(inputs[i]);
            const glm::vec3 copied = copy.evaluate(inputs[i]);
            for (int c = 0; c < 3; ++c) {
                identical = identical &&
                    std::bit_cast<uint32_t>(reference[i][c]) == std::bit_cast<uint32_t>(other[c]) &&
                    std::bit_cast<uint32_t>(reference[i][c]) == std::bit_cast<uint32_t>(copied[c]);
            }
        }
        check(identical, "independent constructions and copies are bit-identical");

        constexpr unsigned threadCount = 8;
        std::array<bool, threadCount> matches{};
        std::vector<std::thread> threads;
        for (unsigned t = 0; t < threadCount; ++t) {
            threads.emplace_back([&, t] {
                bool same = true;
                for (int pass = 0; pass < 3; ++pass) {
                    for (size_t i = t; i < inputs.size(); i += 3) {
                        const glm::vec3 out = a.evaluate(inputs[i]);
                        same = same && out == reference[i];
                    }
                }
                matches[t] = same;
            });
        }
        for (std::thread& thread : threads) thread.join();
        check(std::all_of(matches.begin(), matches.end(), [](bool m) { return m; }),
            "concurrent evaluation matches single-threaded results");
    }

    void encodings() {
        check(std::abs(encodeAces2Pq(100.0f) - 1.0f) < 1e-6f, "PQ 10000 nits encodes to 1");
        check(std::abs(encodeAces2Pq(0.0f) - 7.309427e-07f) < 1e-9f, "PQ black code");
        check(std::abs(encodeAces2Pq(1.0f) - 0.50807853f) < 1e-6f, "PQ 100 nits");
        check(encodeAces2Pq(-1.0f) == -encodeAces2Pq(1.0f), "PQ mirrors negatives");
        check(encodeAces2Srgb(0.0f) == 0.0f && encodeAces2Srgb(-1.0f) == 0.0f,
            "sRGB clamps non-positive");
        check(std::abs(encodeAces2Srgb(1.0f) - 1.0f) < 1e-6f, "sRGB white");
        check(std::abs(encodeAces2Srgb(0.18f) - 0.46135613f) < 2e-6f, "sRGB mid grey");
        // C1-continuous moncurve: no step at the break point.
        const float below = encodeAces2Srgb(0.0030398f);
        const float above = encodeAces2Srgb(0.0030400f);
        check(above > below && above - below < 1e-5f, "sRGB continuous at the break");
    }

    // M9c C3: no bright input may collapse to black (the reference's NaN at
    // J = limitJMax). A 64^3 lattice on the LUT shaper, at several peaks, for the
    // SDR and HDR parameter sets: any node brighter than 1 in any channel must not
    // come out exactly black, and every output must be finite.
    void noCollapseAtPeaks() {
        std::vector<float> axis(64);
        for (uint32_t i = 0; i < axis.size(); ++i)
            axis[i] = static_cast<float>(shaperInverse(i / 63.0, -10.0, 16.0));
        for (const float peak : { 100.0f, 300.0f, 600.0f, 1000.0f, 1600.0f, 4000.0f }) {
            for (const bool hdr : { false, true }) {
                Aces2DisplayParameters parameters = hdr ? hdrParameters(peak) : sdrParameters();
                parameters.peakLuminanceNits = peak;
                const Aces2OutputTransform transform(parameters);
                uint32_t collapsed = 0, nonFinite = 0;
                for (const float r : axis) for (const float g : axis) for (const float b : axis) {
                    const glm::vec3 out = transform.evaluate({ r, g, b });
                    if (!finite(out)) ++nonFinite;
                    if ((std::max)({ r, g, b }) > 1.0f && out == glm::vec3(0.0f)) ++collapsed;
                }
                if (collapsed || nonFinite)
                    std::cerr << "  peak " << peak << (hdr ? " hdr" : " sdr") << ": collapsed "
                        << collapsed << ", non-finite " << nonFinite << '\n';
                check(collapsed == 0 && nonFinite == 0, "no bright input collapses to black");
            }
        }
    }

    // M9c C3 (owner gate 1): the default smooths the reference's gamut-edge switch;
    // it differs from Academy-exact only where that switch acts, by a few codes.
    void smoothGamutEdge() {
        std::vector<float> axis(48);
        for (uint32_t i = 0; i < axis.size(); ++i)
            axis[i] = static_cast<float>(shaperInverse(i / 47.0, -10.0, 16.0));
        const Aces2OutputTransform smooth(hdrParameters(1000.0f));
        const Aces2OutputTransform exact(academyExact(hdrParameters(1000.0f)));
        size_t differing = 0, total = 0;
        float maximum = 0.0f;
        for (const float r : axis) for (const float g : axis) for (const float b : axis) {
            const glm::vec3 a = smooth.evaluateEncoded({ r, g, b }, Aces2Encoding::St2084Pq);
            const glm::vec3 e = exact.evaluateEncoded({ r, g, b }, Aces2Encoding::St2084Pq);
            const float d = (std::max)({ std::abs(a.x - e.x), std::abs(a.y - e.y),
                std::abs(a.z - e.z) });
            ++total;
            if (d > 1.0e-6f) ++differing;
            maximum = (std::max)(maximum, d);
            check(finite(a), "smoothed output finite");
        }
        std::cout << "  smooth vs Academy-exact: " << differing << " of " << total
            << " differ, max " << maximum << " PQ\n";
        check(differing * 50 < total, "smoothing acts on under 2% of the lattice");
        check(maximum <= 0.05f, "smoothing changes PQ by at most 0.05");
    }

} // namespace

int main() {
    try {
        referenceVectors();
        oracleLattice("aces2_rec709_100nit_srgb_128.irlt",
            Aces2OutputTransform(academyExact(sdrParameters())),
            Aces2Encoding::SrgbPiecewise, 0.5 / 255.0, 1e-4);
        oracleLattice("aces2_p3d65_1000nit_rec2100_pq_128.irlt",
            Aces2OutputTransform(academyExact(hdrParameters(1000.0f))), Aces2Encoding::St2084Pq,
            1.0 / 1023.0, 5e-5);
        peakSweep();
        noCollapseAtPeaks();
        smoothGamutEdge();
        robustness();
        determinismAndConcurrency();
        encodings();
    }
    catch (const std::exception& error) {
        std::cerr << "exception: " << error.what() << '\n';
        ++g_failures;
    }
    std::cout << (g_failures == 0 ? "[PASS]" : "[FAIL]")
        << " engine ACES 2 output transform (" << g_failures << " failures)\n";
    return g_failures == 0 ? 0 : 1;
}
