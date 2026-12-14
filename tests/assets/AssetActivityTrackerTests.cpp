// Editor asset-activity tracker: queue/start/progress/finish lifecycle, the
// stage-to-step mapping, a monotonic overall fraction, late worker reports,
// scope ownership and retention of finished entries.
#include "assets/AssetActivityTracker.h"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>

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

    void testModelCookLifecycle() {
        AssetActivityTracker tracker;
        const uint64_t id = tracker.queue(AssetActivityKind::ModelCook,
            "models/alfa_romeo/alfa_romeo.gltf");
        CHECK(id != 0);
        auto snapshot = tracker.snapshot();
        CHECK(snapshot.queued.size() == 1 && snapshot.running.empty());
        CHECK(snapshot.queued[0].label == "alfa_romeo.gltf");
        CHECK(snapshot.queued[0].sourcePath == "models/alfa_romeo/alfa_romeo.gltf");

        tracker.start(id, "prepare", "Parsing the model source");
        snapshot = tracker.snapshot();
        CHECK(snapshot.running.size() == 1 && snapshot.queued.empty());
        const AssetActivity& running = snapshot.running[0];
        CHECK(running.state == AssetActivityState::Running);
        CHECK(running.stageLabel == "Reading source");
        CHECK(running.step == 1 && running.stepCount == 7);
        CHECK(running.fraction == 0.0f);

        tracker.progress(id, "textures", 38, 76, "Embedded texture view");
        snapshot = tracker.snapshot();
        CHECK(snapshot.running[0].step == 3);
        CHECK(snapshot.running[0].stageLabel == "Processing textures");
        const float halfTextures = snapshot.running[0].fraction;
        CHECK(halfTextures > 2.0f / 7.0f && halfTextures < 3.0f / 7.0f);

        // A late report from an earlier stage keeps the step and the bar.
        tracker.progress(id, "materials", 1, 2, "late");
        snapshot = tracker.snapshot();
        CHECK(snapshot.running[0].step == 3);
        CHECK(snapshot.running[0].fraction >= halfTextures);

        // Unknown stages keep the step and show their id.
        tracker.progress(id, "custom-stage", 0, 0, "");
        snapshot = tracker.snapshot();
        CHECK(snapshot.running[0].stageLabel == "custom-stage");
        CHECK(snapshot.running[0].step == 3);

        tracker.progress(id, "geometry-lods", 1, 1, "done");
        snapshot = tracker.snapshot();
        CHECK(snapshot.running[0].step == 5);
        CHECK(snapshot.running[0].fraction <= 5.0f / 7.0f + 1e-6f);

        tracker.finish(id, AssetActivityState::Succeeded);
        snapshot = tracker.snapshot();
        CHECK(snapshot.running.empty());
        CHECK(snapshot.recent.size() == 1);
        CHECK(snapshot.recent[0].state == AssetActivityState::Succeeded);
        CHECK(snapshot.recent[0].fraction == 1.0f);
        CHECK(snapshot.succeededTotal == 1 && snapshot.failedTotal == 0);

        // Late worker callbacks after finish are ignored.
        tracker.progress(id, "artifact", 1, 1, "late");
        tracker.finish(id, AssetActivityState::Failed, "late");
        snapshot = tracker.snapshot();
        CHECK(snapshot.running.empty() && snapshot.recent.size() == 1);
        CHECK(snapshot.failedTotal == 0);
        CHECK(tracker.idle());
    }

    void testCookObserverAndScopes() {
        AssetActivityTracker tracker;
        {
            auto scope = beginAssetActivity(&tracker, AssetActivityKind::EnvironmentCook,
                "hdri/sky.hdr", "prepare");
            const auto observer = scope->cookObserver();
            observer(AssetCookContext::Progress{ .stage = "importer", .detail = "Filtering" });
            auto snapshot = tracker.snapshot();
            CHECK(snapshot.running.size() == 1);
            CHECK(snapshot.running[0].stageLabel == "Filtering environment");
            CHECK(snapshot.running[0].detail == "Filtering");
            scope->fail("bad pixels");
            scope->succeed(); // no effect after fail
        }
        auto snapshot = tracker.snapshot();
        CHECK(snapshot.recent.size() == 1);
        CHECK(snapshot.recent[0].state == AssetActivityState::Failed);
        CHECK(snapshot.recent[0].diagnostic == "bad pixels");

        {
            // Released without a result: recorded as cancelled, not lost.
            auto scope = beginAssetActivity(&tracker, AssetActivityKind::ModelReload,
                "models/a.gltf", "prepare");
        }
        snapshot = tracker.snapshot();
        CHECK(snapshot.running.empty());
        CHECK(snapshot.recent.size() == 2);
        CHECK(snapshot.recent[0].state == AssetActivityState::Cancelled);

        // A null tracker scope does nothing.
        auto empty = beginAssetActivity(nullptr, AssetActivityKind::ModelCook, "x", "prepare");
        empty->stage("textures");
        CHECK(!empty->cookObserver());
        empty->succeed();
    }

    void testRetention() {
        AssetActivityTracker tracker(AssetActivityTracker::Retention{
            .succeeded = 100ms, .failed = 1000ms, .maximumRecent = 3 });
        const auto ok = tracker.begin(AssetActivityKind::Import, "a.gltf", "copy");
        tracker.finish(ok, AssetActivityState::Succeeded);
        const auto bad = tracker.begin(AssetActivityKind::Import, "b.gltf", "copy");
        tracker.finish(bad, AssetActivityState::Failed, "missing buffer");
        const auto now = AssetActivity::Clock::now();
        auto snapshot = tracker.snapshot(now);
        CHECK(snapshot.recent.size() == 2);
        CHECK(snapshot.recent[0].label == "b.gltf");
        snapshot = tracker.snapshot(now + 500ms);
        CHECK(snapshot.recent.size() == 1 && snapshot.recent[0].label == "b.gltf");
        snapshot = tracker.snapshot(now + 2000ms);
        CHECK(snapshot.recent.empty());
        CHECK(snapshot.succeededTotal == 1 && snapshot.failedTotal == 1);

        for (int index = 0; index < 5; ++index) {
            tracker.finish(tracker.begin(AssetActivityKind::Import, "c.gltf", "copy"),
                AssetActivityState::Failed, "x");
        }
        CHECK(tracker.snapshot().recent.size() == 3);

        // Import steps and catalog refresh labels.
        CHECK(assetActivityStageInfo(AssetActivityKind::Import, "catalog").step == 3);
        CHECK(assetActivityStageInfo(AssetActivityKind::CatalogRefresh, "catalog").label ==
            "Scanning assets");
        CHECK(assetActivityStageInfo(AssetActivityKind::Thumbnail, "render").step == 3);
        const auto refresh = tracker.begin(AssetActivityKind::CatalogRefresh, "", "catalog");
        CHECK(tracker.snapshot().running[0].label == "asset catalog");
        tracker.finish(refresh, AssetActivityState::Succeeded);
    }

} // namespace

int main() {
    testModelCookLifecycle();
    testCookObserverAndScopes();
    testRetention();
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "AssetActivityTrackerTests passed\n";
    return EXIT_SUCCESS;
}
