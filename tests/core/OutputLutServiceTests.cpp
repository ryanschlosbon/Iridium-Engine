// M9c C3: the output LUT service. The generated (engine ACES 2) bake reproduces the
// pinned Academy LUTs in the same tiled shaper layout, and requests supersede each
// other correctly (pinned discards a bake in flight, the newest generated request
// wins, repeats do nothing).
#include "app/OutputLutService.h"
#include "renderer/color/SceneColor.h"

#include <glm/gtc/packing.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <filesystem>
#include <iostream>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    using namespace Iridium;

    [[nodiscard]] Color::AcesOutputLut pinned(bool hdr) {
        return Color::loadAcesOutputLut(std::filesystem::path(PROJECT_ROOT_DIR) /
            "assets" / "color" / (hdr ? "aces2_p3d65_1000nit_rec2100_pq_128.irlt"
                : "aces2_rec709_100nit_srgb_128.irlt"));
    }

    bool generatedBakeMatchesPinned() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4 });
        for (const bool hdr : { false, true }) {
            const Color::AcesOutputLut reference = pinned(hdr);
            const Color::AcesOutputLut baked = OutputLutService::bakeNow(
                { .mode = OutputLutMode::Generated, .hdr = hdr, .peakNits = 1000.0f,
                    .academyExactGamutEdge = true,   // oracle comparison: the pinned shape
                    .lutSize = 128, .fitShaperToInputClamp = false, .halfPrecision = false },
                &tasks);
            CHECK(baked.size == reference.size && baked.minimumLog2 == reference.minimumLog2 &&
                baked.maximumLog2 == reference.maximumLog2);
            CHECK(baked.rgba32f.size() == reference.rgba32f.size());
            double maximum = 0.0;
            uint32_t singularities = 0;
            for (size_t texel = 0; texel < reference.rgba32f.size(); texel += 4) {
                const bool referenceBlack = reference.rgba32f[texel] == 0.0f &&
                    reference.rgba32f[texel + 1] == 0.0f && reference.rgba32f[texel + 2] == 0.0f;
                const bool bakedWhite = baked.rgba32f[texel] > 0.99f &&
                    baked.rgba32f[texel + 1] > 0.99f && baked.rgba32f[texel + 2] > 0.99f;
                if (referenceBlack && bakedWhite) { ++singularities; continue; }
                for (int c = 0; c < 3; ++c)
                    maximum = (std::max)(maximum, static_cast<double>(std::abs(
                        baked.rgba32f[texel + c] - reference.rgba32f[texel + c])));
                CHECK(baked.rgba32f[texel + 3] == 1.0f);
            }
            std::cout << "  " << (hdr ? "hdr" : "sdr") << ": max " << maximum
                << ", reference singularities " << singularities << '\n';
            CHECK(maximum <= (hdr ? 1.0 / 1023.0 : 0.5 / 255.0));
            CHECK(singularities == (hdr ? 0u : 4u));
        }
        return true;
    }

    // Owner gate 1: generated tables are 192^3 RGBA16F with the shaper top at the
    // transform's input clamp; each node is the direct evaluation rounded to half.
    bool productionShape() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4 });
        const OutputLutRequest request{ .mode = OutputLutMode::Generated, .hdr = true,
            .peakNits = 460.0f };
        const Color::AcesOutputLut lut = OutputLutService::bakeNow(request, &tasks);
        Color::Aces2DisplayParameters parameters{};
        parameters.peakLuminanceNits = 460.0f;
        parameters.limitingPrimaries = Color::Aces2Gamut::P3D65;
        parameters.encodingPrimaries = Color::Aces2Gamut::Rec2020;
        const Color::Aces2OutputTransform transform(parameters);
        CHECK(lut.size == 192 && lut.halfPrecision() && lut.rgba32f.empty());
        CHECK(lut.rgba16f.size() == lut.nodeCount() * 4);
        // The 2D tile atlas: 64 tiles of 192^2 a row, 3 rows (12288 x 576).
        CHECK(lut.tileColumns() == 64 && lut.width() == 12288 && lut.height() == 576);
        CHECK(Color::AcesOutputLut::atlasColumns(128) == 128 &&
            Color::AcesOutputLut::texelIndex(128, 128, 3, 5, 7) == (5u * 128 + 7) * 128 + 3);
        CHECK(Color::AcesOutputLut::texelIndex(192, 64, 3, 5, 130) ==
            (2u * 192 + 5) * 12288 + 2 * 192 + 3);
        CHECK(lut.minimumLog2 == -10.0f &&
            lut.maximumLog2 == std::log2(transform.summary().forwardLimit));
        CHECK(lut.maximumLog2 > 5.0f && lut.maximumLog2 < 16.0f);
        const auto axis = [&lut](uint32_t i) {
            const double l = lut.minimumLog2 + (static_cast<double>(i) / (lut.size - 1)) *
                (static_cast<double>(lut.maximumLog2) - lut.minimumLog2);
            return static_cast<float>(std::exp2(l) - std::exp2(-10.0));
        };
        for (const uint32_t x : { 0u, 37u, 120u, 191u })
            for (const uint32_t y : { 0u, 64u, 191u })
                for (const uint32_t z : { 5u, 150u }) {
                    const glm::vec3 e = transform.evaluateEncoded({ axis(x), axis(y), axis(z) },
                        Color::Aces2Encoding::St2084Pq);
                    const size_t texel = (static_cast<size_t>((z / 64) * 192 + y) * 12288 +
                        (z % 64) * 192 + x) * 4;
                    CHECK(lut.rgba16f[texel] == glm::packHalf1x16(e.x) &&
                        lut.rgba16f[texel + 1] == glm::packHalf1x16(e.y) &&
                        lut.rgba16f[texel + 2] == glm::packHalf1x16(e.z));
                }
        // The CPU twin samples it: an exact node returns its (half) value.
        const std::array<float, 3> node = Color::sampleAcesOutputLutEncoded(lut,
            { axis(120), axis(64), axis(150) });
        CHECK(std::isfinite(node[0]) && node[0] >= 0.0f && node[0] <= 1.0f);
        std::cout << "  production: 192^3 RGBA16F, shaper top 2^" << lut.maximumLog2 << '\n';
        return true;
    }

    // M9c C4: an Iridium Neutral table holds the operator's encoded nodes, generates
    // even when the mode says pinned, and differs from the ACES 2 table.
    bool neutralBake() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4 });
        OutputLutRequest request{ .mode = OutputLutMode::Pinned, .hdr = true,
            .peakNits = 1000.0f, .outputOperator = Color::OutputOperator::IridiumNeutral,
            .referenceWhiteNits = 203.0f };
        CHECK(request.generates());
        OutputLutRequest aces = request;
        aces.outputOperator = Color::OutputOperator::Aces2;
        CHECK(!aces.generates() && !(aces == request));
        OutputLutRequest whiter = request;
        whiter.referenceWhiteNits = 250.0f;
        CHECK(!(whiter == request));
        const auto start = std::chrono::steady_clock::now();
        const Color::AcesOutputLut lut = OutputLutService::bakeNow(request, &tasks);
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        Color::OutputOperatorParameters parameters{};
        parameters.peakNits = 1000.0f;
        parameters.limitingPrimaries = Color::Aces2Gamut::P3D65;
        parameters.encodingPrimaries = Color::Aces2Gamut::Rec2020;
        const auto op = Color::makeOutputOperator(Color::OutputOperator::IridiumNeutral, parameters);
        CHECK(lut.size == 192 && lut.halfPrecision());
        CHECK(lut.maximumLog2 == std::log2(op->traits().inputLimit));
        const auto axis = [&lut](uint32_t i) {
            const double l = lut.minimumLog2 + (static_cast<double>(i) / (lut.size - 1)) *
                (static_cast<double>(lut.maximumLog2) - lut.minimumLog2);
            return static_cast<float>(std::exp2(l) - std::exp2(-10.0));
        };
        for (const uint32_t x : { 0u, 90u, 191u })
            for (const uint32_t y : { 3u, 120u })
                for (const uint32_t z : { 60u, 170u }) {
                    const glm::vec3 e = Color::encodeAces2Display(
                        op->evaluate({ axis(x), axis(y), axis(z) }), Color::Aces2Encoding::St2084Pq);
                    const size_t texel = Color::AcesOutputLut::texelIndex(
                        lut.size, lut.tileColumns(), x, y, z) * 4;
                    CHECK(lut.rgba16f[texel] == glm::packHalf1x16(e.x) &&
                        lut.rgba16f[texel + 1] == glm::packHalf1x16(e.y) &&
                        lut.rgba16f[texel + 2] == glm::packHalf1x16(e.z));
                }
        std::cout << "  neutral: 192^3 bake " << ms << " ms, shaper top 2^"
                  << lut.maximumLog2 << '\n';
        return true;
    }

    // M9d D2: display adaptation is part of the table and of its key. Identity
    // settings key as absent, operators that ignore the settings do not rebake, and a
    // non-identity setting generates even on the pinned ACES 2 route.
    bool adaptedBake() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4 });
        const OutputLutRequest base{ .mode = OutputLutMode::Pinned, .hdr = true,
            .peakNits = 1000.0f, .outputOperator = Color::OutputOperator::IridiumNeutral,
            .referenceWhiteNits = 203.0f, .gamutCompressionFocus = 1.0f };
        OutputLutRequest dark = base;
        dark.adaptation.surround = Color::Surround::Dark;
        CHECK(dark.appliesAdaptation() && !(dark == base));
        OutputLutRequest lifted = base;
        lifted.adaptation.minimumNits = 0.05f;
        CHECK(!(lifted == base) && !(lifted == dark));
        OutputLutRequest gentler = dark;
        gentler.adaptation.surroundModel = Color::SurroundModel::Bt2390;
        CHECK(!(gentler == dark));

        // Two spellings of the identity are the same request as none.
        OutputLutRequest identity = base;
        identity.adaptation.surround = Color::Surround::Bright;
        identity.adaptation.surroundStrength = 0.0f;
        CHECK(!identity.appliesAdaptation() && identity == base);
        OutputLutRequest dimStrong = base;
        dimStrong.adaptation.surroundModel = Color::SurroundModel::Bt2390;
        CHECK(dimStrong == base);

        // AgX ignores the settings, so they do not change its request.
        OutputLutRequest agx = base;
        agx.outputOperator = Color::OutputOperator::AgX;
        OutputLutRequest agxDark = agx;
        agxDark.adaptation.surround = Color::Surround::Dark;
        CHECK(!agxDark.appliesAdaptation() && agxDark == agx);

        // Pinned ACES 2 stays pinned at the identity and generates otherwise.
        OutputLutRequest aces{ .mode = OutputLutMode::Pinned, .hdr = false,
            .outputOperator = Color::OutputOperator::Aces2 };
        CHECK(!aces.generates());
        OutputLutRequest acesBright = aces;
        acesBright.adaptation.surround = Color::Surround::Bright;
        CHECK(acesBright.generates() && !(acesBright == aces));

        // The table holds the adapted operator's nodes.
        const Color::AcesOutputLut lut = OutputLutService::bakeNow(lifted, &tasks);
        Color::OutputOperatorParameters parameters{};
        parameters.peakNits = 1000.0f;
        parameters.limitingPrimaries = Color::Aces2Gamut::P3D65;
        parameters.encodingPrimaries = Color::Aces2Gamut::Rec2020;
        parameters.gamutCompressionFocus = 1.0f;
        parameters.adaptation = lifted.adaptation;
        const auto op = Color::makeOutputOperator(Color::OutputOperator::IridiumNeutral,
            parameters);
        const auto axis = [&lut](uint32_t i) {
            const double l = lut.minimumLog2 + (static_cast<double>(i) / (lut.size - 1)) *
                (static_cast<double>(lut.maximumLog2) - lut.minimumLog2);
            return static_cast<float>(std::exp2(l) -
                std::exp2(static_cast<double>(lut.minimumLog2)));
        };
        for (const uint32_t x : { 0u, 40u, 130u }) {
            for (const uint32_t y : { 0u, 96u }) {
                for (const uint32_t z : { 0u, 170u }) {
                    const glm::vec3 e = Color::encodeAces2Display(
                        op->evaluate({ axis(x), axis(y), axis(z) }),
                        Color::Aces2Encoding::St2084Pq);
                    const size_t texel = Color::AcesOutputLut::texelIndex(
                        lut.size, lut.tileColumns(), x, y, z) * 4;
                    CHECK(lut.rgba16f[texel] == glm::packHalf1x16(e.x) &&
                        lut.rgba16f[texel + 1] == glm::packHalf1x16(e.y) &&
                        lut.rgba16f[texel + 2] == glm::packHalf1x16(e.z));
                }
            }
        }
        // Scene black is the display's black level, not zero.
        const size_t origin = Color::AcesOutputLut::texelIndex(lut.size, lut.tileColumns(),
            0, 0, 0) * 4;
        const float blackCode = glm::unpackHalf1x16(lut.rgba16f[origin]);
        CHECK(std::abs(Color::decodeSt2084ToNits(blackCode) - 0.05) < 0.005);
        return true;
    }

    // M9c C5: a grade folds in before the operator (nodes = operator(grade(x))), forces
    // a generated table, joins request equality, and a darkening grade raises the
    // shaper top so the operator's range stays reachable.
    bool gradedBake() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4 });
        Color::ColorGrade grade;
        grade.gain = glm::vec3(0.5f);
        grade.temperatureKelvin = 5000.0f;
        OutputLutRequest request{ .mode = OutputLutMode::Pinned, .hdr = false,
            .outputOperator = Color::OutputOperator::IridiumNeutral, .grade = grade };
        CHECK(request.generates());
        OutputLutRequest ungraded = request;
        ungraded.grade = {};
        CHECK(!(ungraded == request));
        const Color::AcesOutputLut lut = OutputLutService::bakeNow(request, &tasks);
        const Color::AcesOutputLut plain = OutputLutService::bakeNow(ungraded, &tasks);
        CHECK(lut.maximumLog2 > plain.maximumLog2);
        Color::OutputOperatorParameters parameters{};
        const auto op = Color::makeOutputOperator(Color::OutputOperator::IridiumNeutral, parameters);
        const Color::ColorGradeFunction f(grade);
        const auto axis = [&lut](uint32_t i) {
            const double l = lut.minimumLog2 + (static_cast<double>(i) / (lut.size - 1)) *
                (static_cast<double>(lut.maximumLog2) - lut.minimumLog2);
            return static_cast<float>(std::exp2(l) - std::exp2(-10.0));
        };
        for (const uint32_t x : { 10u, 100u, 180u })
            for (const uint32_t y : { 50u, 150u })
                for (const uint32_t z : { 20u, 120u }) {
                    const glm::vec3 e = Color::encodeAces2Display(
                        op->evaluate(f.apply({ axis(x), axis(y), axis(z) })),
                        Color::Aces2Encoding::SrgbPiecewise);
                    const size_t texel = Color::AcesOutputLut::texelIndex(
                        lut.size, lut.tileColumns(), x, y, z) * 4;
                    CHECK(lut.rgba16f[texel] == glm::packHalf1x16(e.x) &&
                        lut.rgba16f[texel + 1] == glm::packHalf1x16(e.y) &&
                        lut.rgba16f[texel + 2] == glm::packHalf1x16(e.z));
                }
        return true;
    }

    // M9c C5e: a folded table bakes op(G_project(G_volume(x))); the volume grade joins
    // request equality and forces generation.
    bool foldedBake() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4 });
        Color::ColorGrade project;
        project.contrast = 1.2f;
        Color::ColorGrade volume;
        volume.vibrance = 0.4f;
        volume.temperatureKelvin = 7000.0f;
        OutputLutRequest base{ .mode = OutputLutMode::Pinned, .hdr = false,
            .outputOperator = Color::OutputOperator::Aces2 };
        CHECK(!base.generates());
        OutputLutRequest folded = base;
        folded.grade = project;
        folded.volumeGrade = volume;
        CHECK(folded.generates());
        OutputLutRequest projectOnly = folded;
        projectOnly.volumeGrade = {};
        CHECK(!(projectOnly == folded));
        const Color::AcesOutputLut lut = OutputLutService::bakeNow(folded, &tasks);
        Color::OutputOperatorParameters parameters{};
        parameters.peakNits = 100.0f;
        parameters.limitingPrimaries = Color::Aces2Gamut::Rec709;
        parameters.encodingPrimaries = Color::Aces2Gamut::Rec709;
        const auto op = Color::makeOutputOperator(Color::OutputOperator::Aces2, parameters);
        const Color::ColorGradeFunction fp(project), fv(volume);
        const auto axis = [&lut](uint32_t i) {
            const double l = lut.minimumLog2 + (static_cast<double>(i) / (lut.size - 1)) *
                (static_cast<double>(lut.maximumLog2) - lut.minimumLog2);
            return static_cast<float>(std::exp2(l) - std::exp2(-10.0));
        };
        for (const uint32_t x : { 10u, 100u, 180u })
            for (const uint32_t y : { 50u, 150u })
                for (const uint32_t z : { 20u, 120u }) {
                    const glm::vec3 e = Color::encodeAces2Display(
                        op->evaluate(fp.apply(fv.apply({ axis(x), axis(y), axis(z) }))),
                        Color::Aces2Encoding::SrgbPiecewise);
                    const size_t texel = Color::AcesOutputLut::texelIndex(
                        lut.size, lut.tileColumns(), x, y, z) * 4;
                    CHECK(lut.rgba16f[texel] == glm::packHalf1x16(e.x) &&
                        lut.rgba16f[texel + 1] == glm::packHalf1x16(e.y) &&
                        lut.rgba16f[texel + 2] == glm::packHalf1x16(e.z));
                }
        return true;
    }

    bool requestsSupersedeCorrectly() {
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 2 });
        OutputLutService service(tasks);
        CHECK(!service.takeReady());
        // Pinned loads synchronously; a repeat does nothing.
        service.request({ .mode = OutputLutMode::Pinned, .hdr = false });
        CHECK(service.takeReady().has_value());
        service.request({ .mode = OutputLutMode::Pinned, .hdr = false });
        CHECK(!service.takeReady());
        // A generated bake completes in the background.
        const OutputLutRequest hdr600{ .mode = OutputLutMode::Generated, .hdr = true,
            .peakNits = 600.0f };
        service.request(hdr600);
        service.waitForPending();
        auto baked = service.takeReady();
        CHECK(baked.has_value() && service.published() && *service.published() == hdr600);
        CHECK(service.lastBakeMilliseconds() > 0.0);
        service.request(hdr600);
        CHECK(!service.takeReady());
        // The newest of two queued generated requests wins.
        service.request({ .mode = OutputLutMode::Generated, .hdr = true, .peakNits = 800.0f });
        const OutputLutRequest hdr1600{ .mode = OutputLutMode::Generated, .hdr = true,
            .peakNits = 1600.0f };
        service.request({ .mode = OutputLutMode::Generated, .hdr = true, .peakNits = 1200.0f });
        service.request(hdr1600);
        service.waitForPending();
        baked = service.takeReady();
        CHECK(baked.has_value() && *service.published() == hdr1600);
        // A pinned request discards a bake in flight.
        service.request({ .mode = OutputLutMode::Generated, .hdr = true, .peakNits = 2000.0f });
        const OutputLutRequest pinnedHdr{ .mode = OutputLutMode::Pinned, .hdr = true };
        service.request(pinnedHdr);
        service.waitForPending();
        baked = service.takeReady();
        CHECK(baked.has_value() && *service.published() == pinnedHdr);
        CHECK(!service.takeReady());
        // A peak change only matters for generated HDR.
        CHECK((OutputLutRequest{ .mode = OutputLutMode::Pinned, .hdr = true, .peakNits = 600.0f } ==
            OutputLutRequest{ .mode = OutputLutMode::Pinned, .hdr = true, .peakNits = 1600.0f }));
        CHECK(!(OutputLutRequest{ .mode = OutputLutMode::Generated, .hdr = true, .peakNits = 600.0f } ==
            OutputLutRequest{ .mode = OutputLutMode::Generated, .hdr = true, .peakNits = 1600.0f }));
        return true;
    }

    // A bake the frame loop waits for must not queue behind background work: a long
    // asset cook holding every background slot froze the engine on an HDR switch.
    bool bakeIsNotBlockedByBackgroundWork() {
        struct Cook final : Tasks::TaskSet {
            Cook() : TaskSet(Tasks::TaskPriority::Background, 20'000, 1, "test.cook") {}
            void execute(Tasks::TaskRange range, uint32_t) override {
                for (uint32_t i = range.begin; i < range.end; ++i) {
                    if (stop.load(std::memory_order_relaxed)) return;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    done.fetch_add(1, std::memory_order_relaxed);
                }
            }
            std::atomic<bool> stop{ false };
            std::atomic<uint32_t> done{ 0 };
        };
        // As in the engine: some workers are kept free of background work. The cook
        // takes every background slot (two here) for about twenty seconds.
        Tasks::TaskSystem tasks(Tasks::TaskSystemConfig{ .workerThreadCount = 4,
            .reservedFrameWorkers = 2 });
        Cook cook;
        tasks.submit(cook);
        while (cook.done.load() < 8) std::this_thread::yield();

        OutputLutService service(tasks);
        const auto start = std::chrono::steady_clock::now();
        service.request({ .mode = OutputLutMode::Generated, .hdr = true, .peakNits = 600.0f,
            .lutSize = 33 });
        service.waitForPending();
        const double seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();
        const bool cookStillRunning = !cook.isComplete();
        const bool baked = service.takeReady().has_value();
        cook.stop.store(true);
        tasks.wait(cook);
        std::cout << "  baked in " << seconds << " s while the cook was "
            << (cookStillRunning ? "still running" : "finished") << '\n';
        CHECK(baked);
        CHECK(cookStillRunning);
        CHECK(seconds < 10.0);
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "generated bake matches pinned", generatedBakeMatchesPinned },
        std::pair{ "production shape (192^3 RGBA16F, fitted shaper)", productionShape },
        std::pair{ "Iridium Neutral bake", neutralBake },
        std::pair{ "adapted bake (black level, surround)", adaptedBake },
        std::pair{ "graded bake", gradedBake },
        std::pair{ "folded bake", foldedBake },
        std::pair{ "requests supersede correctly", requestsSupersedeCorrectly },
        std::pair{ "bake is not blocked by background work", bakeIsNotBlockedByBackgroundWork },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
