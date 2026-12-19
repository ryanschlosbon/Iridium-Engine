#pragma once
#include "../EditorPanel.h"

namespace Iridium { struct EditorPreferences; }
struct EditorDisplayCalibration;

// Edit > Preferences: per-machine editor preferences (not project settings).
class PreferencesPanel : public EditorPanel {
public:
    PreferencesPanel(bool* isOpenPtr, Iridium::EditorPreferences* preferencesPtr,
        bool* preferencesChangedPtr, EditorDisplayCalibration* displayCalibrationPtr);

    void OnImGuiRender(Registry& registry, Iridium::AssetManager* assetManager) override;

private:
    bool* isOpen;
    Iridium::EditorPreferences* preferences;
    bool* preferencesChanged;
    // M9d: the Display section opens the calibration window (also Edit > Display
    // Calibration). The calibration itself is saved in display.calibration.json.
    EditorDisplayCalibration* displayCalibration;
};
