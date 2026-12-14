// Editor preferences: the per-machine file round-trips, defaults to no frame
// limit, clamps out-of-range limits and reports a malformed file; the frame
// pacer holds a fixed cadence and restarts it after a long stall.
#include "app/EditorPreferencesFile.h"
#include "app/FrameRatePacer.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

    using namespace Iridium;
    using namespace std::chrono_literals;

    int failures = 0;
#define CHECK(condition)                                                              \
    do {                                                                              \
        if (!(condition)) {                                                           \
            std::cerr << "check failed: " #condition " (" << __FILE__ << ":" << __LINE__ \
                      << ")\n";                                                       \
            ++failures;                                                               \
        }                                                                             \
    } while (false)

    std::filesystem::path scratch(const char* name) {
        const std::filesystem::path directory =
            std::filesystem::temp_directory_path() / "iridium-editor-preferences-tests";
        std::filesystem::create_directories(directory);
        return directory / name;
    }

    void write(const std::filesystem::path& path, const char* text) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    }

    void testDefaultsAndRoundTrip() {
        const EditorPreferences defaults{};
        CHECK(!defaults.frameRateLimitEnabled);
        CHECK(defaults.activeFrameRateLimit() == 0u);

        EditorPreferences authored{};
        authored.frameRateLimitEnabled = true;
        authored.frameRateLimit = 165;
        CHECK(authored.activeFrameRateLimit() == 165u);
        const std::filesystem::path path = scratch("roundtrip.json");
        std::string diagnostic;
        CHECK(saveEditorPreferences(path, authored, diagnostic));
        EditorPreferences loaded{};
        CHECK(loadEditorPreferences(path, loaded, diagnostic));
        CHECK(loaded == authored);
    }

    void testMissingClampedAndMalformed() {
        std::string diagnostic;
        EditorPreferences preferences{};
        CHECK(loadEditorPreferences(scratch("missing.json"), preferences, diagnostic));
        CHECK(preferences == EditorPreferences{});

        const std::filesystem::path high = scratch("high.json");
        write(high, R"({"frame_rate_limit":{"enabled":true,"frames_per_second":100000}})");
        CHECK(loadEditorPreferences(high, preferences, diagnostic));
        CHECK(preferences.frameRateLimit == EditorPreferences::MaximumFrameRateLimit);
        const std::filesystem::path low = scratch("low.json");
        write(low, R"({"frame_rate_limit":{"frames_per_second":1}})");
        CHECK(loadEditorPreferences(low, preferences, diagnostic));
        CHECK(preferences.frameRateLimit == EditorPreferences::MinimumFrameRateLimit);
        CHECK(preferences.frameRateLimitEnabled); // untouched by a file without it

        const std::filesystem::path malformed = scratch("malformed.json");
        write(malformed, "{ not json");
        EditorPreferences kept{};
        kept.frameRateLimit = 90;
        CHECK(!loadEditorPreferences(malformed, kept, diagnostic));
        CHECK(!diagnostic.empty());
        CHECK(kept.frameRateLimit == 90u);
    }

    void testPacerCadence() {
        using Clock = FrameRatePacer::Clock;
        FrameRatePacer pacer;
        const Clock::time_point t0{ 1s };
        CHECK(!pacer.nextFrameStart(0, t0)); // off: never waits
        CHECK(!pacer.nextFrameStart(100, t0)); // first limited frame starts at once
        // A fast frame waits for the next 10 ms boundary.
        const auto second = pacer.nextFrameStart(100, t0 + 2ms);
        CHECK(second && *second == t0 + 10ms);
        // A slightly late frame starts at once and keeps the cadence.
        CHECK(!pacer.nextFrameStart(100, t0 + 23ms));
        const auto fourth = pacer.nextFrameStart(100, t0 + 25ms);
        CHECK(fourth && *fourth == t0 + 30ms);
        // A stall longer than one period restarts the cadence (no catch-up burst).
        CHECK(!pacer.nextFrameStart(100, t0 + 200ms));
        const auto resumed = pacer.nextFrameStart(100, t0 + 201ms);
        CHECK(resumed && *resumed == t0 + 210ms);
        // Changing the limit restarts the cadence at the new period.
        CHECK(!pacer.nextFrameStart(50, t0 + 300ms));
        const auto changed = pacer.nextFrameStart(50, t0 + 301ms);
        CHECK(changed && *changed == t0 + 320ms);
        // Turning it off never waits.
        CHECK(!pacer.nextFrameStart(0, t0 + 302ms));
    }

} // namespace

int main() {
    testDefaultsAndRoundTrip();
    testMissingClampedAndMalformed();
    testPacerCadence();
    std::error_code error;
    std::filesystem::remove_all(
        std::filesystem::temp_directory_path() / "iridium-editor-preferences-tests", error);
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "EditorPreferencesTests passed\n";
    return 0;
}
