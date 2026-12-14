#pragma once

#include <cstdint>

namespace Iridium {

    // Per-machine editor preferences (Edit > Preferences), persisted in the
    // gitignored `<repo>/editor.preferences.json`. Unlike Project Settings they
    // describe this workstation, not the project. Interactive runs only:
    // benchmark and capture runs never load them.
    struct EditorPreferences {
        static constexpr uint32_t MinimumFrameRateLimit = 30;
        static constexpr uint32_t MaximumFrameRateLimit = 1000;

        // Caps the interactive frame rate (CPU-side pacing before each frame).
        // Off by default: the engine otherwise renders as fast as the GPU allows.
        bool frameRateLimitEnabled = false;
        uint32_t frameRateLimit = 144;

        [[nodiscard]] uint32_t activeFrameRateLimit() const noexcept {
            return frameRateLimitEnabled ? frameRateLimit : 0u;
        }

        bool operator==(const EditorPreferences&) const = default;
    };

} // namespace Iridium
