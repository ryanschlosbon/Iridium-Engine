// M9c C3: the output LUT service. The generated (engine ACES 2) bake reproduces the
// pinned Academy LUTs in the same tiled shaper layout, and requests supersede each
// other correctly (pinned discards a bake in flight, the newest generated request
// wins, repeats do nothing).
#include "app/OutputLutService.h"

#include <array>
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
                    .academyExactGamutEdge = true },   // oracle comparison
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

} // namespace

int main() {
    const std::array tests{
        std::pair{ "generated bake matches pinned", generatedBakeMatchesPinned },
        std::pair{ "requests supersede correctly", requestsSupersedeCorrectly },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
