#pragma once
#include "../EditorPanel.h"

namespace Iridium { struct EditorPreferences; }

// Edit > Preferences: per-machine editor preferences (not project settings).
class PreferencesPanel : public EditorPanel {
public:
    PreferencesPanel(bool* isOpenPtr, Iridium::EditorPreferences* preferencesPtr,
        bool* preferencesChangedPtr);

    void OnImGuiRender(Registry& registry, Iridium::AssetManager* assetManager) override;

private:
    bool* isOpen;
    Iridium::EditorPreferences* preferences;
    bool* preferencesChanged;
};
