#pragma once
#include "../EditorPanel.h"
#include <imgui.h>

struct EditorOutputSettings;
namespace Iridium { struct ProjectShadowSettings; }
namespace Iridium { struct ProjectReflectionProbeSettings; }
namespace Iridium { class AssetCatalog; }

class ProjectSettingsPanel : public EditorPanel {
public:
    // We pass the pointer to the specific boolean that controls this window
    ProjectSettingsPanel(bool* isOpenPtr, EditorOutputSettings* outputSettingsPtr,
        Iridium::ProjectShadowSettings* shadowSettingsPtr,
        bool* shadowSettingsChangedPtr,
        Iridium::ProjectReflectionProbeSettings* reflectionProbeSettingsPtr,
        bool* reflectionProbeSettingsChangedPtr,
        int* layeredInterfaceOverridePtr);

    void OnImGuiRender(Registry& registry, Iridium::AssetManager* assetManager) override;

    // M9c C5c: the catalog the look-LUT picker lists (null: none in this run).
    const Iridium::AssetCatalog* assetCatalog = nullptr;

private:
    bool* isOpen;
    EditorOutputSettings* outputSettings;
    Iridium::ProjectShadowSettings* shadowSettings;
    bool* shadowSettingsChanged;
    Iridium::ProjectReflectionProbeSettings* reflectionProbeSettings;
    bool* reflectionProbeSettingsChanged;
    int* layeredInterfaceOverride;
    int selectedCategory_ = 0;
    ImGuiTextFilter search_;
};
