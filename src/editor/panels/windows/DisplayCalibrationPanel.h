#pragma once
#include "../EditorPanel.h"

struct EditorDisplayCalibration;

// Edit > Display Calibration (M9d D2c): per-machine profiles for the display the
// window is on, and the calibration screen that measures one.
//
// The window lists the display's profiles, chooses which one applies, and lets the
// values be typed in. "Calibrate" opens the screen: the editor then presents the
// output full window, and drawScreen() draws only a small, dim control box, so the
// editor's own light does not disturb what is being measured.
class DisplayCalibrationPanel : public EditorPanel {
public:
    explicit DisplayCalibrationPanel(EditorDisplayCalibration* statePtr);

    void OnImGuiRender(Registry& registry, Iridium::AssetManager* assetManager) override;
    // The calibration screen's controls; call instead of the editor UI while the
    // session is open.
    void drawScreen();

private:
    EditorDisplayCalibration* state;
    int editedProfile = 0;      // index into the display's profiles
    char nameBuffer[64]{};      // the edited profile's name, or the session's
    int nameBufferFor = -2;     // which profile nameBuffer holds (-1: the session)
};
