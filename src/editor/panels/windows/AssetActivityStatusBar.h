#pragma once

#include "assets/AssetActivityTracker.h"

#include <optional>

// The asset browser's bottom status bar: the import or cook in progress (file,
// stage, step, bounded progress, elapsed time), how many more are running or
// queued, and the last result. Hovering lists everything in the snapshot.
//
// A cancellable activity gets a Cancel button, and a cancelled one that can
// run again a Retry button; right-clicking the bar lists every activity that
// can be cancelled or retried, not only the one the bar shows.
namespace AssetActivityStatusBar {

    // What the user asked for this frame. The caller forwards it to
    // AssetActivityTracker::requestCancel / requestRetry.
    struct Action {
        enum class Kind { None, Cancel, Retry };
        Kind kind = Kind::None;
        uint64_t activityId = 0;
    };

    // Height to reserve below the browser layout, including the separator.
    [[nodiscard]] float reservedHeight();

    [[nodiscard]] Action draw(const Iridium::AssetActivitySnapshot& snapshot,
        Iridium::AssetActivity::Clock::time_point now);

    // The running activity the bar shows: imports and user-visible cooks
    // before catalog refreshes and thumbnails; oldest first within a rank.
    [[nodiscard]] const Iridium::AssetActivity* primary(
        const Iridium::AssetActivitySnapshot& snapshot);

    // Recent results worth a line once nothing runs: every failure, and
    // successes of imports, settings changes and cooks (not thumbnails or
    // catalog refreshes, which run often in the background).
    [[nodiscard]] const Iridium::AssetActivity* lastResult(
        const Iridium::AssetActivitySnapshot& snapshot);

} // namespace AssetActivityStatusBar
