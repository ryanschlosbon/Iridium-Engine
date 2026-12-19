#include "DisplayCalibrationPanel.h"

#include "editor/EditorUIState.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

    using namespace Iridium;

    namespace Limits = DisplayCalibrationLimits;

    constexpr const char* SurroundNames[] = { "Dark room", "Dim room (reference)", "Bright room" };
    constexpr const char* SurroundModelNames[] = { "Appearance model (stronger)",
        "ITU-R BT.2390 (gentler)" };

    [[nodiscard]] const char* choiceText(DisplayProfileChoice choice) {
        switch (choice) {
        case DisplayProfileChoice::CommandLine: return "from the command line";
        case DisplayProfileChoice::Selected: return "selected here";
        case DisplayProfileChoice::Automatic: return "chosen automatically";
        case DisplayProfileChoice::None: break;
        }
        return "";
    }

    // An optional value: a checkbox that sets or unsets it, and its number.
    bool optionalNits(const char* label, std::optional<float>& value, float fallback,
        float minimum, float maximum, const char* format, float speed) {
        bool changed = false;
        ImGui::PushID(label);
        bool set = value.has_value();
        if (ImGui::Checkbox("##set", &set)) {
            if (set) value = std::clamp(fallback, minimum, maximum);
            else value.reset();
            changed = true;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!value.has_value());
        float number = value.value_or(std::clamp(fallback, minimum, maximum));
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::DragFloat(label, &number, speed, minimum, maximum, format,
                ImGuiSliderFlags_AlwaysClamp) && value.has_value()) {
            value = number;
            changed = true;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
        return changed;
    }

    // The room settings shared by the window and the calibration screen.
    bool surroundControls(DisplayProfile& profile) {
        bool changed = false;
        int surround = static_cast<int>(profile.surround);
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::Combo("Room", &surround, SurroundNames, 3)) {
            profile.surround = static_cast<Color::Surround>(surround);
            changed = true;
        }
        ImGui::BeginDisabled(profile.surround == Color::Surround::Dim);
        ImGui::SetNextItemWidth(220.0f);
        changed |= ImGui::SliderFloat("Strength", &profile.surroundStrength, 0.0f, 1.0f, "%.2f",
            ImGuiSliderFlags_AlwaysClamp);
        int model = static_cast<int>(profile.surroundModel);
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::Combo("Method", &model, SurroundModelNames, 2)) {
            profile.surroundModel = static_cast<Color::SurroundModel>(model);
            changed = true;
        }
        ImGui::EndDisabled();
        return changed;
    }

    void sourceRow(const char* label, const char* value, DisplayValueSource source) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(label);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(value);
        ImGui::TableNextColumn();
        const std::string_view name = displayValueSourceName(source);
        ImGui::TextDisabled("%.*s", static_cast<int>(name.size()), name.data());
    }

    struct StepText {
        const char* title;
        const char* instruction;
    };

    [[nodiscard]] StepText stepText(CalibrationStep step) {
        switch (step) {
        case CalibrationStep::Peak:
            return { "Peak brightness",
                "Raise the level until the plus sign disappears into the square, then "
                "lower it one step so it is only just gone. That level is the brightest "
                "your display shows in a small highlight." };
        case CalibrationStep::FullFrame:
            return { "Full-screen brightness",
                "The same test with the whole screen lit. Raise the level until the "
                "plus sign disappears. Many displays dim a full bright screen, so this "
                "is usually lower than the peak. It is bright: look away if needed." };
        case CalibrationStep::Black:
            return { "Black level",
                "Lower the level until the plus sign just disappears into the black "
                "screen. Do this in your usual room lighting. If you can still see it "
                "at 0.0005, set 0." };
        case CalibrationStep::ReferenceWhite:
            return { "Reference white",
                "The white patch is how bright white paper in the scene will look. Set "
                "a level that is comfortable in this room, or leave it to the project." };
        case CalibrationStep::Surround:
            return { "Room brightness",
                "The scene is shown with this profile applied. Pick the room you are in. "
                "A dark room raises contrast and a bright room lowers it." };
        case CalibrationStep::Review:
            break;
        }
        return { "Review and save",
            "The scene is shown with this profile applied. Name the profile and save it." };
    }

} // namespace

DisplayCalibrationPanel::DisplayCalibrationPanel(EditorDisplayCalibration* statePtr)
    : state(statePtr) {
}

void DisplayCalibrationPanel::OnImGuiRender(Registry&, Iridium::AssetManager*) {
    if (!state->showWindow || state->session.open) return;
    DisplayCalibrationStatus& status = state->status;
    ImGui::SetNextWindowSize(ImVec2(560, 640), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Display Calibration", &state->showWindow)) {
        ImGui::End();
        return;
    }
    ImGui::TextDisabled("Saved for this machine only (display.calibration.json).");
    ImGui::Spacing();

    if (status.displayId.empty()) {
        ImGui::TextWrapped("The display this window is on could not be identified, so it "
            "cannot be calibrated.");
        ImGui::End();
        return;
    }
    ImGui::Text("Display: %s", status.displayName.empty() ? "monitor"
        : status.displayName.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("(%s)", status.displayId.c_str());
    ImGui::Text("Windows reports: peak %.0f nits, full screen %.0f nits",
        status.reportedPeakNits, status.reportedFullFrameNits);
    if (status.activeProfile.empty())
        ImGui::Text("Profile in use: none");
    else
        ImGui::Text("Profile in use: %s (%s)", status.activeProfile.c_str(),
            choiceText(status.activeChoice));
    if (!status.writable) {
        ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1.0f),
            "Read-only in this run: changes apply now but are not saved.");
    }
    if (!status.hdrOutput) {
        ImGui::TextWrapped("HDR output is off, so the calibration screen can only measure "
            "the black level. Turn HDR on in Project Settings > Output to measure the rest.");
    }
    ImGui::Separator();

    CalibratedDisplay* display = nullptr;
    for (CalibratedDisplay& candidate : status.calibration.displays) {
        if (candidate.id == status.displayId) display = &candidate;
    }
    const CalibrationSeed seed{ status.reportedPeakNits, status.reportedFullFrameNits,
        status.projectReferenceWhiteNits };

    if (ImGui::Button("Calibrate a new profile...")) {
        state->session = beginCalibration(nullptr, seed);
        nameBufferFor = -2;
    }
    if (display == nullptr || display->profiles.empty()) {
        ImGui::TextWrapped("This display has no profiles yet. Calibration measures its real "
            "peak, black level and full-screen brightness, and sets the room. Make one "
            "profile per HDR mode of the monitor (for example True Black 400 and Peak 1000): "
            "the monitor does not report which mode it is in.");
        ImGui::End();
        return;
    }

    // Which profile applies.
    ImGui::Spacing();
    const char* current = display->selectedProfile.empty() ? "Automatic"
        : display->selectedProfile.c_str();
    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::BeginCombo("Profile to use", current)) {
        if (ImGui::Selectable("Automatic", display->selectedProfile.empty())) {
            display->selectedProfile.clear();
            state->changed = true;
        }
        for (const DisplayProfile& profile : display->profiles) {
            if (ImGui::Selectable(profile.name.c_str(),
                    profile.name == display->selectedProfile)) {
                display->selectedProfile = profile.name;
                state->changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("Automatic uses the only profile made at the peak Windows reports "
        "now, and none when that is ambiguous.");

    // The profile being edited.
    ImGui::Separator();
    editedProfile = std::clamp(editedProfile, 0, static_cast<int>(display->profiles.size()) - 1);
    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::BeginCombo("Edit profile", display->profiles[editedProfile].name.c_str())) {
        for (int index = 0; index < static_cast<int>(display->profiles.size()); ++index) {
            if (ImGui::Selectable(display->profiles[index].name.c_str(), index == editedProfile))
                editedProfile = index;
        }
        ImGui::EndCombo();
    }
    DisplayProfile& profile = display->profiles[editedProfile];
    if (nameBufferFor != editedProfile) {
        std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", profile.name.c_str());
        nameBufferFor = editedProfile;
    }
    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::InputText("Name", nameBuffer, sizeof(nameBuffer),
            ImGuiInputTextFlags_EnterReturnsTrue) || ImGui::IsItemDeactivatedAfterEdit()) {
        const std::string name = nameBuffer;
        // Names identify profiles: an empty or taken name is not applied.
        if (!name.empty() && name != profile.name && display->find(name) == nullptr) {
            if (display->selectedProfile == profile.name) display->selectedProfile = name;
            profile.name = name;
            state->changed = true;
        }
        std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", profile.name.c_str());
    }

    bool edited = false;
    edited |= optionalNits("Peak (nits)", profile.peakNits, status.reportedPeakNits,
        Limits::MinimumPeakNits, Limits::MaximumPeakNits, "%.0f", 1.0f);
    edited |= optionalNits("Full-screen limit (nits)", profile.fullFrameNits,
        status.reportedFullFrameNits, Limits::MinimumFullFrameNits,
        Limits::MaximumFullFrameNits, "%.0f", 1.0f);
    edited |= optionalNits("Black level (nits)", profile.blackNits, 0.0f, 0.0f,
        Limits::MaximumBlackNits, "%.4f", 0.0005f);
    edited |= optionalNits("Reference white (nits)", profile.referenceWhiteNits,
        status.projectReferenceWhiteNits, Limits::MinimumReferenceWhiteNits,
        Limits::MaximumReferenceWhiteNits, "%.0f", 1.0f);
    ImGui::TextDisabled("Unticked values are left to Windows, the monitor or the project.");
    ImGui::Spacing();
    edited |= surroundControls(profile);
    ImGui::Spacing();
    ImGui::Text("Made when Windows reported %.0f nits", profile.reportedPeakNits);
    ImGui::SameLine();
    if (ImGui::SmallButton("Use the current report")) {
        profile.reportedPeakNits = status.reportedPeakNits;
        edited = true;
    }
    if (edited) state->changed = true;

    ImGui::Spacing();
    if (ImGui::Button("Recalibrate...")) {
        state->session = beginCalibration(&profile, seed);
        nameBufferFor = -2;
    }
    ImGui::SameLine();
    if (ImGui::Button("Duplicate")) {
        DisplayProfile copy = profile;
        const std::string base = copy.name + " copy";
        copy.name = base;
        for (int suffix = 2; display->find(copy.name) != nullptr; ++suffix)
            copy.name = base + " " + std::to_string(suffix);
        display->profiles.push_back(std::move(copy));
        editedProfile = static_cast<int>(display->profiles.size()) - 1;
        nameBufferFor = -2;
        state->changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete")) ImGui::OpenPopup("Delete profile?");
    if (ImGui::BeginPopupModal("Delete profile?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Delete \"%s\"? This cannot be undone.", profile.name.c_str());
        if (ImGui::Button("Delete")) {
            if (display->selectedProfile == profile.name) display->selectedProfile.clear();
            display->profiles.erase(display->profiles.begin() + editedProfile);
            editedProfile = 0;
            nameBufferFor = -2;
            state->changed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Keep")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // What the output is built for right now.
    ImGui::Separator();
    ImGui::Text("In use now");
    const ResolvedDisplay& resolved = status.resolved;
    if (ImGui::BeginTable("resolved", 3, ImGuiTableFlags_SizingFixedFit)) {
        char text[64];
        std::snprintf(text, sizeof(text), "%.0f nits", resolved.peakNits);
        sourceRow("Peak", text, resolved.peakSource);
        if (resolved.effectiveReferenceWhiteNits() < resolved.referenceWhiteNits)
            std::snprintf(text, sizeof(text), "%.0f nits (capped from %.0f)",
                resolved.effectiveReferenceWhiteNits(), resolved.referenceWhiteNits);
        else
            std::snprintf(text, sizeof(text), "%.0f nits", resolved.referenceWhiteNits);
        sourceRow("Reference white", text, resolved.referenceWhiteSource);
        if (resolved.fullFrameNits > 0.0f)
            std::snprintf(text, sizeof(text), "%.0f nits", resolved.fullFrameNits);
        else
            std::snprintf(text, sizeof(text), "no limit");
        sourceRow("Full-screen limit", text, resolved.fullFrameSource);
        std::snprintf(text, sizeof(text), "%.4f nits", resolved.adaptation.minimumNits);
        sourceRow("Black level", text, resolved.blackSource);
        std::snprintf(text, sizeof(text), "%s, strength %.2f",
            SurroundNames[static_cast<int>(resolved.adaptation.surround)],
            resolved.adaptation.surroundStrength);
        sourceRow("Room", text, resolved.surroundSource);
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Black level and room apply to Iridium Neutral and ACES 2. AgX, "
        "PBR Neutral and the pinned Academy tables ignore them.");
    ImGui::End();
}

void DisplayCalibrationPanel::drawScreen() {
    DisplayCalibrationSession& session = state->session;
    if (!session.open) return;
    const DisplayCalibrationStatus& status = state->status;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // A small box at the bottom, dim, so its own light barely adds to the screen.
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
        viewport->Pos.y + viewport->Size.y - 16.0f), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowSize(ImVec2(620.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.02f, 0.02f, 0.02f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.45f, 0.45f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.10f, 0.10f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.08f, 0.08f, 0.08f, 1.0f));
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
    bool save = false;
    bool cancel = false;
    if (ImGui::Begin("Display calibration", nullptr, flags)) {
        const int stepIndex = static_cast<int>(session.step);
        const StepText text = stepText(session.step);
        ImGui::Text("Display calibration, step %d of %d: %s", stepIndex + 1,
            CalibrationStepCount, text.title);
        ImGui::PushTextWrapPos(600.0f);
        ImGui::TextUnformatted(text.instruction);
        const bool levelNeedsHdr = session.step == CalibrationStep::Peak ||
            session.step == CalibrationStep::FullFrame ||
            session.step == CalibrationStep::ReferenceWhite;
        if (levelNeedsHdr && !status.hdrOutput) {
            ImGui::TextUnformatted("HDR output is off, so this level cannot be shown. Untick "
                "\"Store this value\" to skip the step, or turn HDR on first.");
        }
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        const CalibrationLevel level = calibrationLevel(session);
        if (level.nits != nullptr) {
            const bool fine = session.step == CalibrationStep::Black;
            ImGui::SetNextItemWidth(150.0f);
            ImGui::DragFloat("nits", level.nits, fine ? 0.0005f : 1.0f, level.minimum,
                level.maximum, fine ? "%.4f" : "%.1f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SameLine();
            if (ImGui::Button("-10%")) adjustCalibrationLevel(session, -0.10f);
            ImGui::SameLine();
            if (ImGui::Button("-1%")) adjustCalibrationLevel(session, -0.01f);
            ImGui::SameLine();
            if (ImGui::Button("+1%")) adjustCalibrationLevel(session, 0.01f);
            ImGui::SameLine();
            if (ImGui::Button("+10%")) adjustCalibrationLevel(session, 0.10f);
            ImGui::Checkbox("Store this value", level.keep);
            // Arrow keys move the level while no text field has the keyboard.
            if (!ImGui::GetIO().WantTextInput) {
                const float ratio = ImGui::GetIO().KeyShift ? 0.10f : 0.01f;
                if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true) ||
                    ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
                    adjustCalibrationLevel(session, ratio);
                if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true) ||
                    ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
                    adjustCalibrationLevel(session, -ratio);
            }
            ImGui::TextUnformatted("Arrow keys: 1% steps. Shift: 10% steps.");
        }
        else if (session.step == CalibrationStep::Surround) {
            (void)surroundControls(session.draft);
        }
        else {
            if (nameBufferFor != -1) {
                std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", session.draft.name.c_str());
                nameBufferFor = -1;
            }
            ImGui::SetNextItemWidth(260.0f);
            if (ImGui::InputText("Profile name", nameBuffer, sizeof(nameBuffer)))
                session.draft.name = nameBuffer;
            const DisplayProfile profile = calibratedProfile(session, status.reportedPeakNits);
            const auto line = [](const char* label, const std::optional<float>& value,
                    const char* format) {
                char number[32] = "not stored";
                if (value) std::snprintf(number, sizeof(number), format, *value);
                ImGui::Text("%s: %s", label, number);
            };
            line("Peak", profile.peakNits, "%.0f nits");
            line("Full screen", profile.fullFrameNits, "%.0f nits");
            line("Black level", profile.blackNits, "%.4f nits");
            line("Reference white", profile.referenceWhiteNits, "%.0f nits");
            ImGui::Text("Room: %s, strength %.2f",
                SurroundNames[static_cast<int>(profile.surround)], profile.surroundStrength);
            if (!status.writable)
                ImGui::TextUnformatted("Read-only run: the profile applies now but is not saved.");
        }

        ImGui::Spacing();
        ImGui::BeginDisabled(stepIndex == 0);
        if (ImGui::Button("Back")) previousCalibrationStep(session);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (session.step == CalibrationStep::Review) {
            ImGui::BeginDisabled(session.draft.name.empty());
            if (ImGui::Button("Save profile")) save = true;
            ImGui::EndDisabled();
        }
        else if (ImGui::Button("Next")) {
            nextCalibrationStep(session);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) cancel = true;
        ImGui::SameLine();
        ImGui::TextUnformatted("Esc cancels.");
    }
    ImGui::End();
    ImGui::PopStyleColor(4);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) cancel = true;

    if (save) {
        (void)storeCalibration(state->status.calibration, status.displayId, status.displayName,
            session, status.reportedPeakNits);
        state->changed = true;
        session = {};
        nameBufferFor = -2;
    }
    else if (cancel) {
        session = {};
        nameBufferFor = -2;
    }
}
