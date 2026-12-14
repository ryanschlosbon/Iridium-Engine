#pragma once

#include "assets/AssetActivityTracker.h"

#include <optional>

// The asset browser's bottom status bar: the import or cook in progress (file,
// stage, step, bounded progress, elapsed time), how many more are running or
// queued, and the last result. Hovering lists everything in the snapshot.
namespace AssetActivityStatusBar {

    // Height to reserve below the browser layout, including the separator.
    [[nodiscard]] float reservedHeight();

    void draw(const Iridium::AssetActivitySnapshot& snapshot,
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
