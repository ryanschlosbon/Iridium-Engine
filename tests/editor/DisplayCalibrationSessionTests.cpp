// M9d D2c: the calibration screen's logic: seeding, the pattern each step shows,
// level adjustment, the resulting profile and storing it.
#include "editor/DisplayCalibrationSession.h"

#include <cmath>
#include <iostream>

namespace {

    using namespace Iridium;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }

    bool testSeeding() {
        // A new session starts from what the display reports.
        DisplayCalibrationSession session = beginCalibration(nullptr, { 460.4f, 240.0f, 203.0f });
        CHECK(session.open && session.step == CalibrationStep::Peak);
        CHECK(session.originalName.empty() && !session.draft.name.empty());
        CHECK(session.peakTestNits == 460.4f && session.fullFrameTestNits == 240.0f);
        CHECK(session.referenceWhiteNits == 203.0f && !session.keepReferenceWhite);
        CHECK(session.keepPeak && session.keepFullFrame && session.keepBlack);
        // Implausible reports fall back to safe starting levels.
        session = beginCalibration(nullptr, { 0.0f, 0.0f, 5000.0f });
        CHECK(session.peakTestNits == 1000.0f && session.fullFrameTestNits == 500.0f);
        CHECK(session.referenceWhiteNits == 1000.0f);
        // Revisiting a profile starts from its values.
        DisplayProfile existing;
        existing.name = "Peak 1000";
        existing.peakNits = 980.0f;
        existing.blackNits = 0.02f;
        existing.referenceWhiteNits = 180.0f;
        existing.surround = Color::Surround::Bright;
        session = beginCalibration(&existing, { 460.4f, 240.0f, 203.0f });
        CHECK(session.originalName == "Peak 1000" && session.draft.name == "Peak 1000");
        CHECK(session.peakTestNits == 980.0f && session.blackTestNits == 0.02f);
        CHECK(session.fullFrameTestNits == 240.0f);   // not measured before: the report
        CHECK(session.referenceWhiteNits == 180.0f && session.keepReferenceWhite);
        CHECK(session.draft.surround == Color::Surround::Bright);
        return true;
    }

    bool testPatterns() {
        DisplayCalibrationSession session = beginCalibration(nullptr, { 460.4f, 240.0f, 203.0f });
        // Peak: a 10% patch on black at the test level, the plus beyond any display.
        DisplayCalibrationPattern pattern = calibrationPattern(session);
        CHECK(pattern.active && pattern.backgroundNits == 0.0f);
        CHECK(pattern.patchNits == 460.4f && pattern.symbolNits == 10000.0f);
        CHECK(near(pattern.patchAreaFraction, 0.10f, 1.0e-6f));
        CHECK(!calibrationShowsScene(session));

        nextCalibrationStep(session);   // full frame: the whole screen lit
        pattern = calibrationPattern(session);
        CHECK(session.step == CalibrationStep::FullFrame && pattern.active);
        CHECK(pattern.backgroundNits == 240.0f && pattern.patchNits == 240.0f);
        CHECK(pattern.symbolNits == 10000.0f && pattern.patchAreaFraction == 1.0f);

        nextCalibrationStep(session);   // black: only the plus is lit
        pattern = calibrationPattern(session);
        CHECK(session.step == CalibrationStep::Black && pattern.active);
        CHECK(pattern.backgroundNits == 0.0f && pattern.patchNits == 0.0f);
        CHECK(pattern.symbolNits == session.blackTestNits);

        nextCalibrationStep(session);   // reference white: a white patch on a grey page
        pattern = calibrationPattern(session);
        CHECK(session.step == CalibrationStep::ReferenceWhite && pattern.active);
        CHECK(pattern.patchNits == 203.0f && pattern.symbolNits == 203.0f);
        CHECK(near(pattern.backgroundNits, 0.18f * 203.0f, 1.0e-4f));

        nextCalibrationStep(session);   // surround and review show the scene
        CHECK(session.step == CalibrationStep::Surround);
        CHECK(!calibrationPattern(session).active && calibrationShowsScene(session));
        nextCalibrationStep(session);
        CHECK(session.step == CalibrationStep::Review);
        CHECK(!calibrationPattern(session).active && calibrationShowsScene(session));
        nextCalibrationStep(session);   // no step after the last
        CHECK(session.step == CalibrationStep::Review);
        for (int i = 0; i < 10; ++i) previousCalibrationStep(session);
        CHECK(session.step == CalibrationStep::Peak);

        // A closed session shows nothing.
        session.open = false;
        CHECK(!calibrationPattern(session).active && !calibrationShowsScene(session));
        return true;
    }

    bool testLevels() {
        DisplayCalibrationSession session = beginCalibration(nullptr, { 1000.0f, 250.0f, 203.0f });
        // Relative moves, clamped to the step's range.
        adjustCalibrationLevel(session, 0.01f);
        CHECK(near(session.peakTestNits, 1010.0f, 1.0e-3f));
        adjustCalibrationLevel(session, -0.10f);
        CHECK(near(session.peakTestNits, 909.0f, 1.0e-2f));
        for (int i = 0; i < 200; ++i) adjustCalibrationLevel(session, 0.10f);
        CHECK(session.peakTestNits == 10000.0f);
        for (int i = 0; i < 200; ++i) adjustCalibrationLevel(session, -0.10f);
        CHECK(session.peakTestNits == 100.0f);
        adjustCalibrationLevel(session, 0.0f);
        adjustCalibrationLevel(session, std::nanf(""));
        CHECK(session.peakTestNits == 100.0f);

        // Black reaches exactly zero and climbs back off it.
        session.step = CalibrationStep::Black;
        for (int i = 0; i < 400; ++i) adjustCalibrationLevel(session, -0.10f);
        CHECK(session.blackTestNits == 0.0f);
        adjustCalibrationLevel(session, 0.01f);
        CHECK(session.blackTestNits > 0.0f && session.blackTestNits <= 0.001f);
        for (int i = 0; i < 400; ++i) adjustCalibrationLevel(session, 0.10f);
        CHECK(session.blackTestNits == 2.0f);

        // Steps without a level ignore adjustments.
        session.step = CalibrationStep::Surround;
        CHECK(calibrationLevel(session).nits == nullptr);
        adjustCalibrationLevel(session, 0.10f);
        return true;
    }

    bool testProfileAndStore() {
        DisplayCalibrationSession session = beginCalibration(nullptr, { 460.4f, 240.0f, 203.0f });
        session.draft.name = "True Black 400";
        session.peakTestNits = 455.0f;
        session.fullFrameTestNits = 245.0f;
        session.blackTestNits = 0.0f;
        session.draft.surround = Color::Surround::Dark;
        session.draft.surroundStrength = 0.5f;
        DisplayProfile profile = calibratedProfile(session, 460.4f);
        CHECK(profile.name == "True Black 400" && profile.reportedPeakNits == 460.4f);
        CHECK(profile.peakNits && *profile.peakNits == 455.0f);
        CHECK(profile.fullFrameNits && *profile.fullFrameNits == 245.0f);
        CHECK(profile.blackNits && *profile.blackNits == 0.0f);
        CHECK(!profile.referenceWhiteNits);   // not kept: the project's value stands
        CHECK(profile.surround == Color::Surround::Dark && profile.surroundStrength == 0.5f);
        // A step can be left unmeasured.
        session.keepFullFrame = false;
        session.keepReferenceWhite = true;
        profile = calibratedProfile(session, 0.0f);
        CHECK(!profile.fullFrameNits && profile.referenceWhiteNits);
        CHECK(profile.reportedPeakNits == 0.0f);

        // Storing adds the profile, selects it, and names the display.
        DisplayCalibration calibration;
        std::string name = storeCalibration(calibration, "DEL-A246-0badcafe", "AW3225QF",
            session, 460.4f);
        CHECK(name == "True Black 400");
        CHECK(calibration.displays.size() == 1 && calibration.displays[0].name == "AW3225QF");
        CHECK(calibration.displays[0].profiles.size() == 1);
        CHECK(calibration.displays[0].selectedProfile == "True Black 400");

        // A second new profile with the same name gets a number.
        name = storeCalibration(calibration, "DEL-A246-0badcafe", "AW3225QF", session, 460.4f);
        CHECK(name == "True Black 400 2" && calibration.displays[0].profiles.size() == 2);

        // Revisiting a profile replaces it in place, and may rename it.
        DisplayCalibrationSession revisit = beginCalibration(
            calibration.displays[0].find("True Black 400"), { 460.4f, 240.0f, 203.0f });
        revisit.peakTestNits = 470.0f;
        name = storeCalibration(calibration, "DEL-A246-0badcafe", "AW3225QF", revisit, 460.4f);
        CHECK(name == "True Black 400" && calibration.displays[0].profiles.size() == 2);
        CHECK(*calibration.displays[0].find("True Black 400")->peakNits == 470.0f);
        revisit = beginCalibration(calibration.displays[0].find("True Black 400"),
            { 460.4f, 240.0f, 203.0f });
        revisit.draft.name = "Evening";
        name = storeCalibration(calibration, "DEL-A246-0badcafe", "AW3225QF", revisit, 460.4f);
        CHECK(name == "Evening" && calibration.displays[0].profiles.size() == 2);
        CHECK(calibration.displays[0].find("True Black 400") == nullptr);
        // Renaming onto another profile's name does not overwrite that profile.
        revisit = beginCalibration(calibration.displays[0].find("Evening"),
            { 460.4f, 240.0f, 203.0f });
        revisit.draft.name = "True Black 400 2";
        name = storeCalibration(calibration, "DEL-A246-0badcafe", "AW3225QF", revisit, 460.4f);
        CHECK(name == "True Black 400 2 2" && calibration.displays[0].profiles.size() == 2);

        // Another display gets its own entry.
        (void)storeCalibration(calibration, "device-DISPLAY2", "", session, 0.0f);
        CHECK(calibration.displays.size() == 2);
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "seeding", testSeeding },
        { "patterns per step", testPatterns },
        { "level adjustment", testLevels },
        { "profile and store", testProfileAndStore },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
