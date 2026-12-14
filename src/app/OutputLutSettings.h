#pragma once

#include <cstdint>

namespace Iridium {

    // M9c C3: which output-transform LUT the output pass samples.
    // Pinned: the Academy/OCIO-baked LUTs (measurement route; default until the
    // owner's gate-1 decision). Generated: the engine-owned ACES 2 fitted to the
    // display (peak and limiting gamut), baked off the frame (OutputLutService).
    enum class OutputLutMode : uint8_t {
        Pinned,
        Generated,
    };

    // M9c C3 (ADR-0018 decision 2): where the HDR peak comes from. Setting: the
    // project/CLI peak (as before). Display: the monitor's reported peak (DXGI),
    // falling back to the setting when the query fails or is implausible.
    enum class DisplayPeakSource : uint8_t {
        Setting,
        Display,
    };

} // namespace Iridium
