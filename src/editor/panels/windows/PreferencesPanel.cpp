#include "PreferencesPanel.h"
#include "editor/EditorPreferences.h"
#include <imgui.h>

PreferencesPanel::PreferencesPanel(bool* isOpenPtr, Iridium::EditorPreferences* preferencesPtr,
    bool* preferencesChangedPtr)
    : isOpen(isOpenPtr), preferences(preferencesPtr), preferencesChanged(preferencesChangedPtr) {
}

void PreferencesPanel::OnImGuiRender(Registry&, Iridium::AssetManager*) {
    if (!*isOpen) return;
    ImGui::SetNextWindowSize(ImVec2(520, 260), ImGuiCond_FirstUseEver);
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
    }
    ImGui::End();
}
