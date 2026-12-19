#include "PreferencesPanel.h"
#include "editor/EditorPreferences.h"
#include "editor/EditorUIState.h"
#include <imgui.h>

PreferencesPanel::PreferencesPanel(bool* isOpenPtr, Iridium::EditorPreferences* preferencesPtr,
    bool* preferencesChangedPtr, EditorDisplayCalibration* displayCalibrationPtr)
    : isOpen(isOpenPtr), preferences(preferencesPtr), preferencesChanged(preferencesChangedPtr),
      displayCalibration(displayCalibrationPtr) {
}

void PreferencesPanel::OnImGuiRender(Registry&, Iridium::AssetManager*) {
    if (!*isOpen) return;
    ImGui::SetNextWindowSize(ImVec2(520, 420), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Preferences", isOpen)) {
        ImGui::TextDisabled("Saved for this machine only (editor.preferences.json).");
        ImGui::Spacing();
        ImGui::Text("Performance");
        ImGui::Separator();

        bool changed = ImGui::Checkbox("Limit frame rate", &preferences->frameRateLimitEnabled);
        ImGui::BeginDisabled(!preferences->frameRateLimitEnabled);
        int limit = static_cast<int>(preferences->frameRateLimit);
        if (ImGui::SliderInt("Maximum FPS", &limit,
                static_cast<int>(Iridium::EditorPreferences::MinimumFrameRateLimit),
                static_cast<int>(Iridium::EditorPreferences::MaximumFrameRateLimit), "%d FPS",
                ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic)) {
            preferences->frameRateLimit = static_cast<uint32_t>(limit);
            changed = true;
        }
        ImGui::TextDisabled("Ctrl+click the slider to type a value.");
        ImGui::EndDisabled();
        ImGui::TextWrapped(
            "Caps how often the editor starts a frame. Off by default, so the engine renders as "
            "fast as the GPU allows. Turning it on lowers GPU power, heat and coil-whine noise "
            "whenever the scene renders faster than the limit. Benchmark and capture runs are "
            "never limited.");
        if (changed) *preferencesChanged = true;

        if (displayCalibration) {
            const Iridium::DisplayCalibrationStatus& status = displayCalibration->status;
            ImGui::Spacing();
            ImGui::Text("Display");
            ImGui::Separator();
            ImGui::TextWrapped("Display: %s", status.displayName.empty()
                ? "not identified" : status.displayName.c_str());
            ImGui::TextWrapped("Calibration profile in use: %s", status.activeProfile.empty()
                ? "none (the values Windows reports)" : status.activeProfile.c_str());
            if (ImGui::Button("Display calibration..."))
                displayCalibration->showWindow = true;
            ImGui::TextWrapped(
                "Measures this screen's peak brightness, full-screen brightness and black level, "
                "and records the room's lighting, so HDR output is fitted to this display. Keep "
                "one profile per display mode (for example HDR 400 True Black and Peak 1000). "
                "Saved for this machine only (display.calibration.json).");
        }
    }
    ImGui::End();
}
