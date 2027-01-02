#pragma once

#include "app/OutputLutSettings.h"
#include "renderer/color/ColorGrade.h"
#include "renderer/color/OutputTransformConfig.h"
#include "renderer/color/Spectral.h"
#include "renderer/rhi/RenderBackendConfig.h"
#include "renderer/rhi/ShadowTypes.h"
#include "renderer/rhi/ReflectionProbeSettings.h"
#include "renderer/rhi/TextureFilteringSettings.h"
#include "assets/AssetBrowserModel.h"
#include "editor/DisplayCalibrationSession.h"
#include "editor/EditorPreferences.h"

#include <array>
#include <optional>
#include <string>

struct EditorOutputSettings {
    Iridium::Color::OutputTransport transport =
        Iridium::Color::OutputTransport::SdrSrgb;
    Iridium::Color::OutputTransport effectiveTransport =
        Iridium::Color::OutputTransport::SdrSrgb;
    std::array<bool, 3> supportedTransports{ true, false, false };
    std::string transportDiagnostic;
    float manualExposureEv = 0.0f;
    float paperWhiteNits = 203.0f;
    float peakNits = 1000.0f;
    // M9c C3: the output LUT (Academy-pinned or engine ACES 2 fitted to the
    // display) and the peak source, plus what the engine reports back.
    Iridium::OutputLutMode outputLutMode = Iridium::OutputLutMode::Generated;
    Iridium::DisplayPeakSource peakSource = Iridium::DisplayPeakSource::WindowsProfile;
    bool aces2AcademyExactGamutEdge = false;
    // M9c C4: the output operator and Iridium Neutral's controls. ACES 2 <-> Neutral
    // switches live; legacy/identity are launch-time (CLI) diagnostics.
    Iridium::Color::OutputOperator outputOperator =
        Iridium::Color::OutputOperator::IridiumNeutral;
    Iridium::NeutralOperatorSettings neutral{};
    // M9c C5: the project grade.
    Iridium::Color::ColorGrade grade{};
    // M9c C6: final-output dither.
    Iridium::OutputDitherSettings dither{};
    // M9d D4: the standard observer for spectral colour.
    Iridium::Color::StandardObserver colorObserver = Iridium::Color::ProductDefaultObserver;
    // M9d D5: thin-film interference.
    bool thinFilm = true;
    float thinFilmStrength = 1.0f;
    bool thinFilmLegacyCosine = false;
    // M9d D6: dispersion in glass.
    bool dispersion = true;
    float dispersionStrength = 1.0f;
    int dispersionSamples = 8;
    int dispersionStaticSamples = 8;
    // M9d D7: emissive balance.
    float emissiveBalance = 0.0f;
    std::string displayStatus;      // the monitor's reported capabilities
    std::string outputLutStatus;    // the LUT in use
    float windowsPeakNits = 0.0f;   // what Windows reports (colour profile or EDID)
    float edidPeakNits = 0.0f;      // the monitor's EDID (0: none)
    // M9.2c: the active mode, and why the last switch failed (if it did).
    Iridium::AntiAliasingMode antiAliasing = Iridium::AntiAliasingMode::None;
    std::string antiAliasingDiagnostic;
    // M9.4: the active bloom settings, and why the last switch failed.
    Iridium::BloomSettings bloom{};
    // M9c C7: the active motion blur settings, and why the last switch failed.
    Iridium::MotionBlurSettings motionBlur{};
    std::string motionBlurDiagnostic;
    // M9c C8: the active depth-of-field settings, and why the last switch failed.
    Iridium::DepthOfFieldSettings depthOfField{};
    std::string depthOfFieldDiagnostic;
    // M9c C9: the active lens effects, and why the last switch failed.
    Iridium::LensEffectsSettings lensEffects{};
    std::string lensEffectsDiagnostic;
    std::string bloomDiagnostic;
    // M7-AF: requested and applied material texture anisotropy (1 = off),
    // and why the last switch failed or was clamped.
    // M8: virtualized geometry detail (applies live), and whether this run
    // draws through the virtualized path at all.
    float geometryErrorPixels = 1.0f;
    float geometryShadowErrorTexels = 1.0f;
    bool geometryVirtualized = false;
    // M8b.4: the cluster page pool in MiB (0 = everything resident). The saved
    // value applies at the next start; `Active` is what this run uses.
    uint32_t geometryPageBudgetMiB = 0;
    uint32_t geometryPageBudgetActiveMiB = 0;
    // M8b.6: the saved geometry path (applies at the next start);
    // geometryVirtualized is what this run does.
    Iridium::GeometryPath geometryPath = Iridium::GeometryPath::Auto;
    // M8b.8 (debug aid, not saved): cluster culling keeps its view while the camera moves.
    bool freezeGeometryCulling = false;
    uint32_t textureAnisotropy = Iridium::DefaultTextureAnisotropy;
    uint32_t effectiveTextureAnisotropy = Iridium::DefaultTextureAnisotropy;
    std::string textureAnisotropyDiagnostic;
    // M9.8: TAA tuning (applies live).
    Iridium::TemporalAntiAliasingTuning taaTuning{};
    // M9.5: the active exposure mode and auto-exposure settings.
    Iridium::ExposureMode exposureMode = Iridium::ExposureMode::Auto;
    Iridium::AutoExposureSettings autoExposure{};
    std::string exposureDiagnostic;
    bool changed = false;
};

// M9d D2c: Edit > Display Calibration. `status` is what the application last
// reported; the window edits `status.calibration` in place and sets `changed`, and
// the application adopts and saves it.
struct EditorDisplayCalibration {
    Iridium::DisplayCalibrationStatus status;
    bool changed = false;
    bool showWindow = false;
    // The calibration screen (full window while open).
    Iridium::DisplayCalibrationSession session;
};

struct EditorUIState {
    // We can add as many booleans here as we want in the future!
    bool showProjectSettings = false;
    bool showPreferences = false;
    bool showProfiler = false;
    bool showPhysicsDebugger = false;
    bool showMaterialDiagnostics = false;
    bool showAssetBrowser = true;
    bool showConsole = true;
    std::optional<Iridium::AssetDragPayload>
        selectedAsset;
    EditorOutputSettings outputSettings;
    Iridium::ProjectShadowSettings shadowSettings;
    bool shadowSettingsChanged = false;
    Iridium::ProjectReflectionProbeSettings reflectionProbeSettings;
    bool reflectionProbeSettingsChanged = false;
    // Edit > Preferences (per machine); `preferencesChanged` marks an edit.
    Iridium::EditorPreferences preferences;
    bool preferencesChanged = false;
    // M9d D2c: per-machine display calibration.
    EditorDisplayCalibration displayCalibration;
    // Session-only renderer quality override; zero preserves authored policy.
    int layeredInterfaceOverride = 0;
    // M9c C3: File > Save Screenshot this frame.
    bool screenshotRequested = false;

    // We will use this one to test the architecture right now
    bool showDemoWindow = false;
};
