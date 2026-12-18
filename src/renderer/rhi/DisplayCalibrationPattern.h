#pragma once

namespace Iridium {

    // M9d D2c: a display-calibration test pattern, in absolute nits. While `active`,
    // the backend draws it in place of the output transform (no operator, exposure,
    // grade or peak clamp), so a calibration screen can show a known luminance and
    // let the user find the display's real limits. Neutral (D65) throughout.
    //
    // Geometry: a background field, a centred patch covering `patchAreaFraction` of
    // the screen (same aspect as the screen; 1 fills it), and a plus-shaped symbol
    // in the middle of the patch.
    //
    // In SDR, 1.0 on the screen is whatever the monitor's SDR white is, so levels
    // are shown relative to SdrWhiteNits and only the dark end is meaningful.
    struct DisplayCalibrationPattern {
        static constexpr float SdrWhiteNits = 100.0f;
        static constexpr float MaximumNits = 10000.0f;

        bool active = false;
        float backgroundNits = 0.0f;
        float patchNits = 0.0f;
        float symbolNits = 0.0f;
        float patchAreaFraction = 0.1f;

        friend bool operator==(const DisplayCalibrationPattern&,
            const DisplayCalibrationPattern&) = default;
    };

} // namespace Iridium
