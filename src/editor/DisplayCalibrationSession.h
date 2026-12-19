#pragma once

// The calibration screen's logic (M9d D2c), free of ImGui so it can be tested: the
// steps, the test pattern each one shows, and the profile the answers produce.
//
// Every level step uses one idea: a field at the level under test with a plus sign
// at a fixed reference level inside it. The user moves the test level until the
// plus can no longer be told from the field, which happens exactly where the
// display stops being able to show a difference.
//   - Peak: a 10% patch on black at the test level, the plus at 10,000 nits. Both
//     clip to the display's real peak once the test level reaches it.
//   - Full frame: the same with the whole screen lit, which finds the level the
//     panel holds before its brightness limiter dims the picture.
//   - Black: a black screen with the plus at the test level. The lowest level that
//     can still be seen is the display's effective black in this room.
//   - Reference white: a white patch on a grey page, set to a comfortable level.
// The surround step shows the scene itself with the draft profile applied.

#include "app/DisplayCalibration.h"
#include "renderer/rhi/DisplayCalibrationPattern.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace Iridium {

    enum class CalibrationStep : uint8_t {
        Peak,
        FullFrame,
        Black,
        ReferenceWhite,
        Surround,
        Review,
    };
    inline constexpr int CalibrationStepCount = 6;

    struct DisplayCalibrationSession {
        bool open = false;
        CalibrationStep step = CalibrationStep::Peak;
        // The profile being built: its name and the room settings are edited here
        // directly; the measured levels come from the test levels below.
        DisplayProfile draft;
        // The profile this session replaces; empty for a new one.
        std::string originalName;
        // The test level of each step, and whether its value is stored. A value that
        // is not stored stays unset in the profile and falls through.
        float peakTestNits = 1000.0f;
        bool keepPeak = true;
        float fullFrameTestNits = 250.0f;
        bool keepFullFrame = true;
        float blackTestNits = 0.05f;
        bool keepBlack = true;
        float referenceWhiteNits = 203.0f;
        bool keepReferenceWhite = false;
    };

    // What the display reports, used to seed a new session.
    struct CalibrationSeed {
        float reportedPeakNits = 0.0f;
        float reportedFullFrameNits = 0.0f;
        float projectReferenceWhiteNits = 203.0f;
    };

    // A session for a new profile, or one that revisits `existing`.
    [[nodiscard]] DisplayCalibrationSession beginCalibration(const DisplayProfile* existing,
        const CalibrationSeed& seed);

    // The test level a step adjusts and its range; null for steps without one.
    struct CalibrationLevel {
        float* nits = nullptr;
        bool* keep = nullptr;
        float minimum = 0.0f;
        float maximum = 0.0f;
    };
    [[nodiscard]] CalibrationLevel calibrationLevel(DisplayCalibrationSession& session) noexcept;

    // Moves the current step's test level by a fraction of itself (levels are
    // judged in ratios), clamped to the step's range. Near zero it moves by a small
    // fixed amount so black can be reached.
    void adjustCalibrationLevel(DisplayCalibrationSession& session, float ratio) noexcept;

    // The pattern the current step shows; inactive when the scene is shown instead.
    [[nodiscard]] DisplayCalibrationPattern calibrationPattern(
        const DisplayCalibrationSession& session) noexcept;

    // True for the steps that show the scene with the draft applied.
    [[nodiscard]] bool calibrationShowsScene(const DisplayCalibrationSession& session) noexcept;

    // The profile the session stands for now. `reportedPeakNits` is recorded so the
    // profile can later be chosen automatically.
    [[nodiscard]] DisplayProfile calibratedProfile(const DisplayCalibrationSession& session,
        float reportedPeakNits);

    void nextCalibrationStep(DisplayCalibrationSession& session) noexcept;
    void previousCalibrationStep(DisplayCalibrationSession& session) noexcept;

    // Writes the session's profile into the display's entry: it replaces the profile
    // the session started from, or is added. A name already used by another profile
    // gets a number appended. The profile becomes the display's selected one.
    // Returns the name it was stored under.
    std::string storeCalibration(DisplayCalibration& calibration, std::string_view displayId,
        std::string_view displayName, const DisplayCalibrationSession& session,
        float reportedPeakNits);

} // namespace Iridium
