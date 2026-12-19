#include "editor/DisplayCalibrationSession.h"

#include <algorithm>
#include <cmath>

namespace Iridium {

    namespace {

        namespace Limits = DisplayCalibrationLimits;

        // The plus sign's level in the peak and full-frame steps: beyond any display.
        constexpr float ClipReferenceNits = DisplayCalibrationPattern::MaximumNits;
        constexpr float PeakPatchArea = 0.10f;
        constexpr float ReferenceWhitePatchArea = 0.30f;
        constexpr float PageGrey = 0.18f;
        // The black step's range, and its smallest move.
        constexpr float MaximumBlackTestNits = 2.0f;
        constexpr float BlackStepNits = 0.0005f;

        [[nodiscard]] float finiteOr(float value, float fallback) noexcept {
            return std::isfinite(value) ? value : fallback;
        }

    } // namespace

    DisplayCalibrationSession beginCalibration(const DisplayProfile* existing,
        const CalibrationSeed& seed) {
        DisplayCalibrationSession session;
        session.open = true;
        session.step = CalibrationStep::Peak;
        const float reportedPeak = seed.reportedPeakNits >= Limits::MinimumPeakNits &&
            seed.reportedPeakNits <= Limits::MaximumPeakNits ? seed.reportedPeakNits : 1000.0f;
        session.peakTestNits = reportedPeak;
        session.fullFrameTestNits = seed.reportedFullFrameNits >= Limits::MinimumFullFrameNits
            ? std::min(seed.reportedFullFrameNits, Limits::MaximumFullFrameNits)
            : 0.5f * reportedPeak;
        session.referenceWhiteNits = std::clamp(finiteOr(seed.projectReferenceWhiteNits, 203.0f),
            Limits::MinimumReferenceWhiteNits, Limits::MaximumReferenceWhiteNits);
        if (existing != nullptr) {
            session.draft = *existing;
            session.originalName = existing->name;
            if (existing->peakNits) session.peakTestNits = *existing->peakNits;
            if (existing->fullFrameNits) session.fullFrameTestNits = *existing->fullFrameNits;
            if (existing->blackNits)
                session.blackTestNits = std::min(*existing->blackNits, MaximumBlackTestNits);
            if (existing->referenceWhiteNits) {
                session.referenceWhiteNits = *existing->referenceWhiteNits;
                session.keepReferenceWhite = true;
            }
        }
        else {
            session.draft.name = "New profile";
        }
        return session;
    }

    CalibrationLevel calibrationLevel(DisplayCalibrationSession& session) noexcept {
        switch (session.step) {
        case CalibrationStep::Peak:
            return { &session.peakTestNits, &session.keepPeak, Limits::MinimumPeakNits,
                Limits::MaximumPeakNits };
        case CalibrationStep::FullFrame:
            return { &session.fullFrameTestNits, &session.keepFullFrame,
                Limits::MinimumFullFrameNits, Limits::MaximumFullFrameNits };
        case CalibrationStep::Black:
            return { &session.blackTestNits, &session.keepBlack, 0.0f, MaximumBlackTestNits };
        case CalibrationStep::ReferenceWhite:
            return { &session.referenceWhiteNits, &session.keepReferenceWhite,
                Limits::MinimumReferenceWhiteNits, Limits::MaximumReferenceWhiteNits };
        case CalibrationStep::Surround:
        case CalibrationStep::Review:
            break;
        }
        return {};
    }

    void adjustCalibrationLevel(DisplayCalibrationSession& session, float ratio) noexcept {
        const CalibrationLevel level = calibrationLevel(session);
        if (level.nits == nullptr || !std::isfinite(ratio) || ratio == 0.0f) return;
        float value = finiteOr(*level.nits, level.minimum);
        // A relative move, but never smaller than the black step: a level at or near
        // zero would otherwise never move.
        const float move = std::max(std::abs(value * ratio), BlackStepNits);
        value += ratio > 0.0f ? move : -move;
        *level.nits = std::clamp(value, level.minimum, level.maximum);
    }

    DisplayCalibrationPattern calibrationPattern(
        const DisplayCalibrationSession& session) noexcept {
        DisplayCalibrationPattern pattern;
        if (!session.open) return pattern;
        switch (session.step) {
        case CalibrationStep::Peak:
            pattern.active = true;
            pattern.backgroundNits = 0.0f;
            pattern.patchNits = session.peakTestNits;
            pattern.symbolNits = ClipReferenceNits;
            pattern.patchAreaFraction = PeakPatchArea;
            break;
        case CalibrationStep::FullFrame:
            pattern.active = true;
            pattern.backgroundNits = session.fullFrameTestNits;
            pattern.patchNits = session.fullFrameTestNits;
            pattern.symbolNits = ClipReferenceNits;
            pattern.patchAreaFraction = 1.0f;
            break;
        case CalibrationStep::Black:
            pattern.active = true;
            pattern.backgroundNits = 0.0f;
            pattern.patchNits = 0.0f;
            pattern.symbolNits = session.blackTestNits;
            pattern.patchAreaFraction = PeakPatchArea;
            break;
        case CalibrationStep::ReferenceWhite:
            pattern.active = true;
            pattern.backgroundNits = PageGrey * session.referenceWhiteNits;
            pattern.patchNits = session.referenceWhiteNits;
            pattern.symbolNits = session.referenceWhiteNits;
            pattern.patchAreaFraction = ReferenceWhitePatchArea;
            break;
        case CalibrationStep::Surround:
        case CalibrationStep::Review:
            break;
        }
        return pattern;
    }

    bool calibrationShowsScene(const DisplayCalibrationSession& session) noexcept {
        return session.open && (session.step == CalibrationStep::Surround ||
            session.step == CalibrationStep::Review);
    }

    DisplayProfile calibratedProfile(const DisplayCalibrationSession& session,
        float reportedPeakNits) {
        DisplayProfile profile = session.draft;
        profile.reportedPeakNits = std::isfinite(reportedPeakNits) && reportedPeakNits > 0.0f
            ? reportedPeakNits : 0.0f;
        const auto stored = [](bool keep, float value, float minimum, float maximum) {
            return keep && std::isfinite(value)
                ? std::optional<float>(std::clamp(value, minimum, maximum)) : std::nullopt;
        };
        profile.peakNits = stored(session.keepPeak, session.peakTestNits,
            Limits::MinimumPeakNits, Limits::MaximumPeakNits);
        profile.fullFrameNits = stored(session.keepFullFrame, session.fullFrameTestNits,
            Limits::MinimumFullFrameNits, Limits::MaximumFullFrameNits);
        profile.blackNits = stored(session.keepBlack, session.blackTestNits, 0.0f,
            Limits::MaximumBlackNits);
        profile.referenceWhiteNits = stored(session.keepReferenceWhite,
            session.referenceWhiteNits, Limits::MinimumReferenceWhiteNits,
            Limits::MaximumReferenceWhiteNits);
        profile.surroundStrength = std::isfinite(profile.surroundStrength)
            ? std::clamp(profile.surroundStrength, 0.0f, 1.0f) : 1.0f;
        return profile;
    }

    void nextCalibrationStep(DisplayCalibrationSession& session) noexcept {
        const int next = static_cast<int>(session.step) + 1;
        if (next < CalibrationStepCount) session.step = static_cast<CalibrationStep>(next);
    }

    void previousCalibrationStep(DisplayCalibrationSession& session) noexcept {
        const int previous = static_cast<int>(session.step) - 1;
        if (previous >= 0) session.step = static_cast<CalibrationStep>(previous);
    }

    std::string storeCalibration(DisplayCalibration& calibration, std::string_view displayId,
        std::string_view displayName, const DisplayCalibrationSession& session,
        float reportedPeakNits) {
        CalibratedDisplay& display = calibration.findOrAdd(displayId, displayName);
        if (display.name.empty()) display.name = displayName;
        DisplayProfile profile = calibratedProfile(session, reportedPeakNits);
        if (profile.name.empty()) profile.name = "Profile";
        DisplayProfile* replaced = session.originalName.empty() ? nullptr
            : display.find(session.originalName);
        // The name must be unique among the display's other profiles.
        const std::string base = profile.name;
        for (int suffix = 2;; ++suffix) {
            const DisplayProfile* clash = display.find(profile.name);
            if (clash == nullptr || clash == replaced) break;
            profile.name = base + " " + std::to_string(suffix);
        }
        const std::string name = profile.name;
        if (replaced != nullptr) *replaced = std::move(profile);
        else display.profiles.push_back(std::move(profile));
        display.selectedProfile = name;
        return name;
    }

} // namespace Iridium
