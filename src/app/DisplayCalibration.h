#pragma once

// Per-machine display calibration (M9d D2, ADR-0018 decision 7).
//
// What a user measured about one physical display in one room: its real peak, its
// black level, a comfortable reference white, how bright a full white frame can be,
// and the room's surround. These belong to the machine, never to a project or a
// volume: they are kept in `display.calibration.json` (gitignored) keyed by the
// display's identity (Platform::DisplayCapabilities::displayId), and reach the image
// only as output-operator display parameters.
//
// A display holds several named profiles, because monitors do not report their
// HDR mode (the owner's reports the same EDID in True Black 400 and Peak 1000).
//
// This header is plain data plus pure functions; the editor includes it for the
// types. File reading and writing is in DisplayCalibrationFile.h.

#include "renderer/color/DisplayAdaptation.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Iridium {

    struct DisplayProfile {
        std::string name;
        // The peak Windows reported when the profile was made. A profile is chosen
        // automatically when it is the only one whose value matches today's report.
        float reportedPeakNits = 0.0f;
        // Measured values. An unset value falls through to the next source.
        std::optional<float> peakNits;
        std::optional<float> blackNits;
        std::optional<float> referenceWhiteNits;
        std::optional<float> fullFrameNits;
        // The room.
        Color::Surround surround = Color::Surround::Dim;
        float surroundStrength = 1.0f;
        Color::SurroundModel surroundModel = Color::SurroundModel::AppearanceModel;

        friend bool operator==(const DisplayProfile&, const DisplayProfile&) = default;
    };

    struct CalibratedDisplay {
        std::string id;     // Platform::DisplayCapabilities::displayId
        std::string name;   // the monitor's product name, for people reading the file
        // The profile the user picked by hand; empty selects automatically.
        std::string selectedProfile;
        std::vector<DisplayProfile> profiles;

        // Inline, so the editor can use them without linking the application.
        [[nodiscard]] const DisplayProfile* find(std::string_view profileName) const noexcept {
            for (const DisplayProfile& profile : profiles) {
                if (profile.name == profileName) return &profile;
            }
            return nullptr;
        }
        [[nodiscard]] DisplayProfile* find(std::string_view profileName) noexcept {
            for (DisplayProfile& profile : profiles) {
                if (profile.name == profileName) return &profile;
            }
            return nullptr;
        }

        friend bool operator==(const CalibratedDisplay&, const CalibratedDisplay&) = default;
    };

    struct DisplayCalibration {
        std::vector<CalibratedDisplay> displays;

        [[nodiscard]] const CalibratedDisplay* find(std::string_view displayId) const noexcept {
            for (const CalibratedDisplay& display : displays) {
                if (display.id == displayId) return &display;
            }
            return nullptr;
        }
        // The display's entry, created when missing.
        [[nodiscard]] CalibratedDisplay& findOrAdd(std::string_view displayId,
            std::string_view displayName) {
            for (CalibratedDisplay& display : displays) {
                if (display.id == displayId) return display;
            }
            CalibratedDisplay& added = displays.emplace_back();
            added.id = displayId;
            added.name = displayName;
            return added;
        }

        friend bool operator==(const DisplayCalibration&, const DisplayCalibration&) = default;
    };

    // Valid ranges; values outside are clamped when read and when resolved.
    namespace DisplayCalibrationLimits {
        inline constexpr float MinimumPeakNits = 100.0f;
        inline constexpr float MaximumPeakNits = 10000.0f;
        inline constexpr float MaximumBlackNits = 20.0f;
        inline constexpr float MinimumReferenceWhiteNits = 80.0f;
        inline constexpr float MaximumReferenceWhiteNits = 1000.0f;
        inline constexpr float MinimumFullFrameNits = 50.0f;
        inline constexpr float MaximumFullFrameNits = 10000.0f;
        // Two reported peaks within this fraction are the same display mode.
        inline constexpr float ReportedPeakTolerance = 0.02f;
    } // namespace DisplayCalibrationLimits

    // Clamps every value into its range and resets non-finite ones.
    [[nodiscard]] DisplayProfile sanitised(DisplayProfile profile) noexcept;

    // ------------------------------------------------------------ selection

    enum class DisplayProfileChoice : uint8_t {
        None,          // no profile applies
        CommandLine,   // --display-profile NAME
        Selected,      // the user's pick, saved with the display
        Automatic,     // the only profile matching the reported peak
    };

    struct SelectedDisplayProfile {
        const DisplayProfile* profile = nullptr;
        DisplayProfileChoice choice = DisplayProfileChoice::None;
    };

    // `commandLineProfile` is --display-profile: empty (not given), "none" (no profile)
    // or a profile name. A name that does not exist selects nothing.
    [[nodiscard]] SelectedDisplayProfile selectDisplayProfile(
        const DisplayCalibration& calibration, std::string_view displayId,
        float reportedPeakNits, std::string_view commandLineProfile) noexcept;

    // ------------------------------------------------------------ resolution

    enum class DisplayValueSource : uint8_t {
        Default,       // the engine's default
        Project,       // project settings
        Windows,       // what Windows reports for the display
        Edid,          // the monitor's EDID
        Calibration,   // the active calibration profile
        CommandLine,
    };

    // Inline, so the editor can use it without linking the application.
    [[nodiscard]] constexpr std::string_view displayValueSourceName(
        DisplayValueSource source) noexcept {
        switch (source) {
        case DisplayValueSource::Default: return "default";
        case DisplayValueSource::Project: return "project";
        case DisplayValueSource::Windows: return "Windows";
        case DisplayValueSource::Edid: return "EDID";
        case DisplayValueSource::Calibration: return "calibration";
        case DisplayValueSource::CommandLine: return "command line";
        }
        return "default";
    }

    // Which display values the command line gave. Each one wins over the profile.
    struct DisplayCommandLine {
        bool peak = false;             // --peak-nits with --display-peak-source setting
        bool referenceWhite = false;   // --reference-white-nits
        bool black = false;            // --display-black-nits
        bool fullFrame = false;        // --display-full-frame-nits
        bool surround = false;         // --surround
        bool surroundStrength = false; // --surround-strength
        bool surroundModel = false;    // --surround-model

        friend bool operator==(const DisplayCommandLine&, const DisplayCommandLine&) = default;
    };

    // Everything the resolution reads besides the profile.
    struct DisplayInputs {
        // The peak from the existing "Peak from" choice (Windows, EDID or setting).
        float peakNits = 1000.0f;
        DisplayValueSource peakSource = DisplayValueSource::Project;
        // The project's reference white, and the command line's when it gave one.
        float referenceWhiteNits = 203.0f;
        // Black level and surround from the command line, or their defaults.
        Color::DisplayAdaptationSettings adaptation{};
        // --display-full-frame-nits (0: none).
        float fullFrameNits = 0.0f;
        DisplayCommandLine commandLine{};
    };

    // The display the output operator is built for, with where each value came from.
    struct ResolvedDisplay {
        float peakNits = 1000.0f;
        DisplayValueSource peakSource = DisplayValueSource::Project;
        // The requested reference white, before the full-frame cap.
        float referenceWhiteNits = 203.0f;
        DisplayValueSource referenceWhiteSource = DisplayValueSource::Project;
        // 0: unknown, no cap.
        float fullFrameNits = 0.0f;
        DisplayValueSource fullFrameSource = DisplayValueSource::Default;
        Color::DisplayAdaptationSettings adaptation{};
        DisplayValueSource blackSource = DisplayValueSource::Default;
        DisplayValueSource surroundSource = DisplayValueSource::Default;

        // The reference white the operator gets: capped so that a frame of diffuse
        // white stays within what the panel shows without dimming.
        [[nodiscard]] float effectiveReferenceWhiteNits() const noexcept {
            return fullFrameNits > 0.0f && fullFrameNits < referenceWhiteNits
                ? fullFrameNits : referenceWhiteNits;
        }

        friend bool operator==(const ResolvedDisplay&, const ResolvedDisplay&) = default;
    };

    // Per value: the command line, then the profile, then `inputs`. With no profile
    // and no command-line values the result is `inputs` unchanged.
    [[nodiscard]] ResolvedDisplay resolveDisplay(const DisplayInputs& inputs,
        const DisplayProfile* profile) noexcept;

    // What the application tells the editor about the display the window is on and
    // the calibration in use (M9d D2c).
    struct DisplayCalibrationStatus {
        DisplayCalibration calibration;
        std::string displayId;      // empty: the display could not be identified
        std::string displayName;
        float reportedPeakNits = 0.0f;        // Windows
        float reportedFullFrameNits = 0.0f;   // Windows
        float projectReferenceWhiteNits = 203.0f;
        std::string activeProfile;            // empty: none
        DisplayProfileChoice activeChoice = DisplayProfileChoice::None;
        ResolvedDisplay resolved;
        // False when edits cannot be saved: the calibration came from
        // --display-calibration-file, the default file could not be read, or this
        // is a run that keeps no per-machine files.
        bool writable = false;
        bool hdrOutput = false;
    };

} // namespace Iridium
