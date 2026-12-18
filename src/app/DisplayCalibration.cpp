#include "app/DisplayCalibration.h"

#include <algorithm>
#include <cmath>

namespace Iridium {

    namespace {

        namespace Limits = DisplayCalibrationLimits;

        void clampOptional(std::optional<float>& value, float minimum, float maximum) noexcept {
            if (!value) return;
            if (!std::isfinite(*value)) {
                value.reset();
                return;
            }
            value = std::clamp(*value, minimum, maximum);
        }

    } // namespace

    DisplayProfile sanitised(DisplayProfile profile) noexcept {
        if (!std::isfinite(profile.reportedPeakNits) || profile.reportedPeakNits < 0.0f)
            profile.reportedPeakNits = 0.0f;
        clampOptional(profile.peakNits, Limits::MinimumPeakNits, Limits::MaximumPeakNits);
        clampOptional(profile.blackNits, 0.0f, Limits::MaximumBlackNits);
        clampOptional(profile.referenceWhiteNits, Limits::MinimumReferenceWhiteNits,
            Limits::MaximumReferenceWhiteNits);
        clampOptional(profile.fullFrameNits, Limits::MinimumFullFrameNits,
            Limits::MaximumFullFrameNits);
        profile.surroundStrength = std::isfinite(profile.surroundStrength)
            ? std::clamp(profile.surroundStrength, 0.0f, 1.0f) : 1.0f;
        return profile;
    }

    SelectedDisplayProfile selectDisplayProfile(const DisplayCalibration& calibration,
        std::string_view displayId, float reportedPeakNits,
        std::string_view commandLineProfile) noexcept {
        if (commandLineProfile == "none") return {};
        const CalibratedDisplay* display = calibration.find(displayId);
        if (display == nullptr) return {};
        if (!commandLineProfile.empty()) {
            const DisplayProfile* profile = display->find(commandLineProfile);
            return { profile, profile ? DisplayProfileChoice::CommandLine
                : DisplayProfileChoice::None };
        }
        if (!display->selectedProfile.empty()) {
            if (const DisplayProfile* profile = display->find(display->selectedProfile))
                return { profile, DisplayProfileChoice::Selected };
        }
        // Automatic: exactly one profile made at the peak Windows reports now.
        if (!(reportedPeakNits > 0.0f)) return {};
        const DisplayProfile* match = nullptr;
        for (const DisplayProfile& profile : display->profiles) {
            if (!(profile.reportedPeakNits > 0.0f)) continue;
            if (std::abs(profile.reportedPeakNits - reportedPeakNits) <=
                Limits::ReportedPeakTolerance * reportedPeakNits) {
                if (match != nullptr) return {};
                match = &profile;
            }
        }
        return { match, match ? DisplayProfileChoice::Automatic : DisplayProfileChoice::None };
    }

    std::string_view displayValueSourceName(DisplayValueSource source) noexcept {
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

    ResolvedDisplay resolveDisplay(const DisplayInputs& inputs,
        const DisplayProfile* profile) noexcept {
        ResolvedDisplay resolved;
        const DisplayCommandLine& cli = inputs.commandLine;
        const std::optional<DisplayProfile> clean =
            profile ? std::optional<DisplayProfile>(sanitised(*profile)) : std::nullopt;

        resolved.peakNits = inputs.peakNits;
        resolved.peakSource = cli.peak ? DisplayValueSource::CommandLine : inputs.peakSource;
        if (!cli.peak && clean && clean->peakNits) {
            resolved.peakNits = *clean->peakNits;
            resolved.peakSource = DisplayValueSource::Calibration;
        }

        resolved.referenceWhiteNits = inputs.referenceWhiteNits;
        resolved.referenceWhiteSource = cli.referenceWhite ? DisplayValueSource::CommandLine
            : DisplayValueSource::Project;
        if (!cli.referenceWhite && clean && clean->referenceWhiteNits) {
            resolved.referenceWhiteNits = *clean->referenceWhiteNits;
            resolved.referenceWhiteSource = DisplayValueSource::Calibration;
        }

        if (cli.fullFrame) {
            resolved.fullFrameNits = inputs.fullFrameNits;
            resolved.fullFrameSource = DisplayValueSource::CommandLine;
        }
        else if (clean && clean->fullFrameNits) {
            resolved.fullFrameNits = *clean->fullFrameNits;
            resolved.fullFrameSource = DisplayValueSource::Calibration;
        }

        resolved.adaptation = inputs.adaptation;
        resolved.blackSource = cli.black ? DisplayValueSource::CommandLine
            : DisplayValueSource::Default;
        if (!cli.black && clean && clean->blackNits) {
            resolved.adaptation.minimumNits = *clean->blackNits;
            resolved.blackSource = DisplayValueSource::Calibration;
        }
        // The room is one setting in three parts; the command line can give any part.
        resolved.surroundSource = (cli.surround || cli.surroundStrength || cli.surroundModel)
            ? DisplayValueSource::CommandLine : DisplayValueSource::Default;
        if (clean) {
            if (!cli.surround) resolved.adaptation.surround = clean->surround;
            if (!cli.surroundStrength)
                resolved.adaptation.surroundStrength = clean->surroundStrength;
            if (!cli.surroundModel) resolved.adaptation.surroundModel = clean->surroundModel;
            if (!cli.surround && !cli.surroundStrength && !cli.surroundModel)
                resolved.surroundSource = DisplayValueSource::Calibration;
        }
        return resolved;
    }

} // namespace Iridium
