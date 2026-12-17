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

    // M9c C3 (ADR-0018 decision 2): where the HDR peak comes from.
    //   Setting: the project/CLI peak.
    //   WindowsProfile: what Windows reports for the display (DXGI). This is the
    //     associated colour profile when there is one (e.g. a vendor True Black 400
    //     profile, or a Windows HDR Calibration profile), otherwise the EDID.
    //   MonitorEdid: the monitor's own EDID HDR metadata for the active connection.
    // Monitors do not report their OSD HDR mode (owner's AW3225QF over DisplayPort:
    // EDID 993.5 nits in every mode; Windows 460.4 from Dell's True Black 400 profile),
    // so modes are chosen by picking the matching source. Implausible or missing
    // values fall back to the setting.
    enum class DisplayPeakSource : uint8_t {
        Setting,
        WindowsProfile,
        MonitorEdid,
    };

    // M9c C4: Iridium Neutral's controls (Color::OutputOperatorParameters). The
    // reference white is the luminance a scene value of 1.0 shows at in HDR (203 nits:
    // BT.2408); the SDR rendering caps it at its 100-nit peak. Gamut compression
    // starts this fraction of the way from neutral to the display's gamut boundary.
    struct NeutralOperatorSettings {
        float referenceWhiteNits = 203.0f;
        float gamutCompressionStart = 0.8f;
        // Lightness out-of-gamut colours compress toward: 0 their own (constant
        // lightness), 1 the display gamut cusp's (keeps more chroma; owner gate 2
        // default, 2026-12-15).
        float gamutCompressionFocus = 1.0f;

        friend bool operator==(const NeutralOperatorSettings&,
            const NeutralOperatorSettings&) = default;
    };

    // M9c C6: triangular-PDF dither at the last integer write (8-bit SDR codes,
    // 10-bit PQ codes; scRGB FP16 gets none). Strength 1 = +/-1 code step, the
    // amplitude that removes banding without bias. Exact black and white stay exact.
    struct OutputDitherSettings {
        bool enabled = true;
        float strength = 1.0f;   // 0..2

        [[nodiscard]] float effectiveStrength() const noexcept {
            return enabled ? strength : 0.0f;
        }
        friend bool operator==(const OutputDitherSettings&,
            const OutputDitherSettings&) = default;
    };

} // namespace Iridium
