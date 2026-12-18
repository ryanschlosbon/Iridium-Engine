// M9d D2: per-machine display calibration: profile selection, the per-value
// precedence (command line, then profile, then the existing sources), the full-frame
// cap, and the file (round trip, clamping, malformed input).
#include "app/DisplayCalibration.h"
#include "app/DisplayCalibrationFile.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>

namespace {

    using namespace Iridium;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    std::filesystem::path scratch(const char* name) {
        const std::filesystem::path directory =
            std::filesystem::temp_directory_path() / "iridium-display-calibration-tests";
        std::filesystem::create_directories(directory);
        return directory / name;
    }

    void write(const std::filesystem::path& path, const char* text) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    }

    DisplayProfile trueBlack() {
        DisplayProfile profile;
        profile.name = "True Black 400";
        profile.reportedPeakNits = 460.4f;
        profile.peakNits = 455.0f;
        profile.blackNits = 0.0f;
        profile.referenceWhiteNits = 180.0f;
        profile.fullFrameNits = 240.0f;
        return profile;
    }

    DisplayProfile peak1000() {
        DisplayProfile profile;
        profile.name = "Peak 1000";
        profile.reportedPeakNits = 1000.0f;
        profile.peakNits = 980.0f;
        profile.blackNits = 0.02f;
        profile.surround = Color::Surround::Bright;
        profile.surroundStrength = 0.5f;
        profile.surroundModel = Color::SurroundModel::Bt2390;
        return profile;
    }

    DisplayCalibration twoProfiles() {
        DisplayCalibration calibration;
        CalibratedDisplay& display = calibration.findOrAdd("DEL-A246-0badcafe", "AW3225QF");
        display.profiles = { trueBlack(), peak1000() };
        return calibration;
    }

    bool testSelection() {
        const DisplayCalibration calibration = twoProfiles();
        const char* id = "DEL-A246-0badcafe";
        // Automatic: the one profile made at today's reported peak (within 2%).
        SelectedDisplayProfile selected = selectDisplayProfile(calibration, id, 460.4f, "");
        CHECK(selected.profile && selected.profile->name == "True Black 400");
        CHECK(selected.choice == DisplayProfileChoice::Automatic);
        selected = selectDisplayProfile(calibration, id, 995.0f, "");
        CHECK(selected.profile && selected.profile->name == "Peak 1000");
        // No profile matches, or the report is missing: none.
        CHECK(selectDisplayProfile(calibration, id, 700.0f, "").profile == nullptr);
        CHECK(selectDisplayProfile(calibration, id, 0.0f, "").profile == nullptr);
        // Another display, or one never calibrated: none.
        CHECK(selectDisplayProfile(calibration, "DEL-A246-11111111", 460.4f, "").profile ==
            nullptr);
        CHECK(selectDisplayProfile({}, id, 460.4f, "").profile == nullptr);

        // Two profiles made at the same reported peak are ambiguous: none, until the
        // user picks one.
        DisplayCalibration ambiguous = twoProfiles();
        ambiguous.displays[0].profiles[1].reportedPeakNits = 460.4f;
        CHECK(selectDisplayProfile(ambiguous, id, 460.4f, "").profile == nullptr);
        ambiguous.displays[0].selectedProfile = "Peak 1000";
        selected = selectDisplayProfile(ambiguous, id, 460.4f, "");
        CHECK(selected.profile && selected.profile->name == "Peak 1000");
        CHECK(selected.choice == DisplayProfileChoice::Selected);

        // The user's pick wins over the automatic match; a pick that no longer
        // exists falls back to automatic.
        DisplayCalibration picked = twoProfiles();
        picked.displays[0].selectedProfile = "Peak 1000";
        selected = selectDisplayProfile(picked, id, 460.4f, "");
        CHECK(selected.profile && selected.profile->name == "Peak 1000");
        picked.displays[0].selectedProfile = "Deleted";
        selected = selectDisplayProfile(picked, id, 460.4f, "");
        CHECK(selected.profile && selected.profile->name == "True Black 400");
        CHECK(selected.choice == DisplayProfileChoice::Automatic);

        // The command line wins over both; "none" turns calibration off; an unknown
        // name selects nothing instead of silently using another profile.
        picked.displays[0].selectedProfile = "Peak 1000";
        selected = selectDisplayProfile(picked, id, 1000.0f, "True Black 400");
        CHECK(selected.profile && selected.profile->name == "True Black 400");
        CHECK(selected.choice == DisplayProfileChoice::CommandLine);
        CHECK(selectDisplayProfile(picked, id, 1000.0f, "none").profile == nullptr);
        CHECK(selectDisplayProfile(picked, id, 1000.0f, "Missing").profile == nullptr);
        return true;
    }

    bool testResolution() {
        DisplayInputs inputs;
        inputs.peakNits = 460.4f;
        inputs.peakSource = DisplayValueSource::Windows;
        inputs.referenceWhiteNits = 203.0f;

        // No profile and no command line: the inputs, unchanged.
        ResolvedDisplay resolved = resolveDisplay(inputs, nullptr);
        CHECK(resolved.peakNits == 460.4f && resolved.peakSource == DisplayValueSource::Windows);
        CHECK(resolved.referenceWhiteNits == 203.0f);
        CHECK(resolved.referenceWhiteSource == DisplayValueSource::Project);
        CHECK(resolved.fullFrameNits == 0.0f);
        CHECK(resolved.effectiveReferenceWhiteNits() == 203.0f);
        CHECK(resolved.adaptation.isIdentity());
        CHECK(resolved.blackSource == DisplayValueSource::Default);
        CHECK(resolved.surroundSource == DisplayValueSource::Default);

        // A profile supplies what it measured; unset values fall through.
        const DisplayProfile bright = peak1000();
        resolved = resolveDisplay(inputs, &bright);
        CHECK(resolved.peakNits == 980.0f && resolved.peakSource == DisplayValueSource::Calibration);
        CHECK(resolved.referenceWhiteNits == 203.0f);
        CHECK(resolved.referenceWhiteSource == DisplayValueSource::Project);
        CHECK(resolved.fullFrameNits == 0.0f);
        CHECK(resolved.adaptation.minimumNits == 0.02f);
        CHECK(resolved.blackSource == DisplayValueSource::Calibration);
        CHECK(resolved.adaptation.surround == Color::Surround::Bright);
        CHECK(resolved.adaptation.surroundStrength == 0.5f);
        CHECK(resolved.adaptation.surroundModel == Color::SurroundModel::Bt2390);
        CHECK(resolved.surroundSource == DisplayValueSource::Calibration);

        // The full-frame level caps the reference white the operator gets.
        DisplayProfile dimPanel = trueBlack();
        dimPanel.referenceWhiteNits = 250.0f;
        dimPanel.fullFrameNits = 200.0f;
        resolved = resolveDisplay(inputs, &dimPanel);
        CHECK(resolved.referenceWhiteNits == 250.0f);
        CHECK(resolved.fullFrameNits == 200.0f);
        CHECK(resolved.effectiveReferenceWhiteNits() == 200.0f);
        const DisplayProfile roomy = trueBlack();   // white 180 under a 240 full frame
        CHECK(resolveDisplay(inputs, &roomy).effectiveReferenceWhiteNits() == 180.0f);

        // Each command-line value wins over the profile, on its own.
        DisplayInputs cli = inputs;
        cli.peakNits = 600.0f;
        cli.commandLine.peak = true;
        cli.referenceWhiteNits = 150.0f;
        cli.commandLine.referenceWhite = true;
        cli.adaptation.minimumNits = 0.3f;
        cli.commandLine.black = true;
        cli.fullFrameNits = 120.0f;
        cli.commandLine.fullFrame = true;
        resolved = resolveDisplay(cli, &bright);
        CHECK(resolved.peakNits == 600.0f && resolved.peakSource == DisplayValueSource::CommandLine);
        CHECK(resolved.referenceWhiteNits == 150.0f);
        CHECK(resolved.referenceWhiteSource == DisplayValueSource::CommandLine);
        CHECK(resolved.adaptation.minimumNits == 0.3f);
        CHECK(resolved.blackSource == DisplayValueSource::CommandLine);
        CHECK(resolved.fullFrameNits == 120.0f);
        CHECK(resolved.effectiveReferenceWhiteNits() == 120.0f);
        // The surround was not given on the command line, so the profile's stays.
        CHECK(resolved.adaptation.surround == Color::Surround::Bright);
        CHECK(resolved.surroundSource == DisplayValueSource::Calibration);

        // --surround dim on the command line beats a bright profile (the measurement
        // route's pin), keeping the profile's other surround parts.
        DisplayInputs pinned = inputs;
        pinned.adaptation.surround = Color::Surround::Dim;
        pinned.commandLine.surround = true;
        pinned.adaptation.minimumNits = 0.0f;
        pinned.commandLine.black = true;
        resolved = resolveDisplay(pinned, &bright);
        CHECK(resolved.adaptation.isIdentity());
        CHECK(resolved.surroundSource == DisplayValueSource::CommandLine);

        // Out-of-range profile values are clamped, non-finite ones dropped.
        DisplayProfile wild = trueBlack();
        wild.peakNits = 50000.0f;
        wild.blackNits = -3.0f;
        wild.referenceWhiteNits = std::numeric_limits<float>::quiet_NaN();
        wild.surroundStrength = 7.0f;
        resolved = resolveDisplay(inputs, &wild);
        CHECK(resolved.peakNits == 10000.0f);
        CHECK(resolved.adaptation.minimumNits == 0.0f);
        CHECK(resolved.referenceWhiteNits == 203.0f);
        CHECK(resolved.adaptation.surroundStrength == 1.0f);
        return true;
    }

    bool testFile() {
        const std::filesystem::path path = scratch("round-trip.json");
        std::filesystem::remove(path);
        std::string diagnostic;
        DisplayCalibration loaded;
        // A missing file is an empty calibration, not an error.
        CHECK(loadDisplayCalibration(path, loaded, diagnostic) && diagnostic.empty());
        CHECK(loaded.displays.empty());

        DisplayCalibration calibration = twoProfiles();
        calibration.displays[0].selectedProfile = "Peak 1000";
        calibration.findOrAdd("device-DISPLAY2", "").profiles.push_back(trueBlack());
        CHECK(saveDisplayCalibration(path, calibration, diagnostic));
        CHECK(!std::filesystem::exists(path.string() + ".tmp"));
        CHECK(loadDisplayCalibration(path, loaded, diagnostic) && diagnostic.empty());
        CHECK(loaded == calibration);

        // Unset values stay unset through the file.
        const DisplayProfile* reread = loaded.displays[0].find("Peak 1000");
        CHECK(reread && !reread->referenceWhiteNits && !reread->fullFrameNits);
        CHECK(reread->blackNits && *reread->blackNits == 0.02f);

        // Values are clamped, and entries without an id or a name, duplicates and a
        // selected profile that does not exist are dropped.
        write(path, R"({ "schema_version": 1, "displays": [
            { "id": "", "profiles": [ { "name": "x" } ] },
            { "id": "A", "name": "Monitor", "selected_profile": "Gone", "profiles": [
                { "name": "", "peak_nits": 500 },
                { "name": "P", "peak_nits": 99999, "black_nits": 400,
                  "reference_white_nits": 5, "full_frame_nits": 1, "surround": "bright",
                  "surround_strength": -2, "surround_model": "bt2390",
                  "reported_peak_nits": "many" },
                { "name": "P", "peak_nits": 300 } ] },
            { "id": "A", "profiles": [] },
            "not an object" ] })");
        CHECK(loadDisplayCalibration(path, loaded, diagnostic) && diagnostic.empty());
        CHECK(loaded.displays.size() == 1 && loaded.displays[0].id == "A");
        CHECK(loaded.displays[0].selectedProfile.empty());
        CHECK(loaded.displays[0].profiles.size() == 1);
        const DisplayProfile& clamped = loaded.displays[0].profiles[0];
        CHECK(*clamped.peakNits == 10000.0f && *clamped.blackNits == 20.0f);
        CHECK(*clamped.referenceWhiteNits == 80.0f && *clamped.fullFrameNits == 50.0f);
        CHECK(clamped.surround == Color::Surround::Bright && clamped.surroundStrength == 0.0f);
        CHECK(clamped.surroundModel == Color::SurroundModel::Bt2390);
        CHECK(clamped.reportedPeakNits == 0.0f);

        // Malformed files and newer schemas are reported and leave nothing loaded.
        write(path, "{ not json");
        loaded = calibration;
        CHECK(!loadDisplayCalibration(path, loaded, diagnostic) && !diagnostic.empty());
        CHECK(loaded.displays.empty());
        write(path, "[]");
        CHECK(!loadDisplayCalibration(path, loaded, diagnostic) && !diagnostic.empty());
        write(path, R"({ "schema_version": 2, "displays": [] })");
        CHECK(!loadDisplayCalibration(path, loaded, diagnostic));
        CHECK(diagnostic.find("schema_version") != std::string::npos);
        write(path, R"({ "displays": [] })");
        CHECK(!loadDisplayCalibration(path, loaded, diagnostic));
        std::filesystem::remove(path);
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "profile selection", testSelection },
        { "value resolution and precedence", testResolution },
        { "calibration file", testFile },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
