#pragma once

#include "ecs/Entity.h"
#include "panels/EditorPanel.h" 
#include "panels/core/ViewPortPanel.h"
#include "panels/windows/AssetViewerPanel.h"
#include "vendor/imguizmo/ImGuizmo.h"
#include "imgui.h"
#include "EditorUIState.h"
#include "EditorSelectionState.h"
#include "EditorAssetDocumentService.h"
#include "EditorTransformSettings.h"
#include "renderer/rhi/RenderDebugView.h"
#include "renderer/rhi/ViewportGridOverlay.h"
#include <vector>
#include <memory>

// Forward declarations to keep the header clean and API-agnostic
namespace Iridium {
    class AssetActivityTracker;
    class AssetCatalog;
    class AssetCatalogService;
    class AssetModelPreparationService;
    class AssetThumbnailService;
    class AssetManager;
    class AssetRuntimeService;
    class CpuProfiler;
    class EngineLog;
    class EditorSceneDocumentService;
    class EditorSceneCommandService;
    class EditorTransactionService;
    namespace Tasks { class TaskSystem; }
}
struct GLFWwindow;

class EditorSystem {
public:
    EditorSystem();
    ~EditorSystem();

    // Removed Vulkan-specific initialization parameters
    void init(GLFWwindow* window, Iridium::CpuProfiler* cpuProfiler,
        bool showProfiler, bool showMaterialDiagnostics,
        Iridium::Color::OutputTransport outputTransport,
        float manualExposureEv, float paperWhiteNits, float peakNits,
        const Iridium::ProjectShadowSettings& shadowSettings,
        const Iridium::ProjectReflectionProbeSettings& reflectionProbeSettings,
        const Iridium::AssetCatalog* assetCatalog,
        Iridium::AssetCatalogService* assetCatalogService,
        Iridium::AssetModelPreparationService*
            assetModelPreparationService,
        Iridium::AssetThumbnailService*
            assetThumbnailService,
        Iridium::AssetActivityTracker* assetActivity,
        Iridium::AssetRuntimeService* assetRuntimeService,
        Iridium::EngineLog* engineLog,
        Iridium::EditorSceneDocumentService* sceneDocumentService,
        Iridium::EditorTransactionService* transactionService,
        Iridium::Tasks::TaskSystem* tasks = nullptr);

    // Backend now handles the physical Vulkan cleanup; this cleans up UI state
    void cleanup();

    // update now uses API-agnostic void* for texture handles
    void update(Registry& registry, Iridium::AssetManager* assetManager,
        const glm::mat4& viewInput, const glm::mat4& projInput,
        void* sceneTextureID, void* glassDepthTextureID,
        float sceneAspect);

    Entity getSelectedEntity() { return selection_.primary; }
    void setSelectedEntity(Entity entity) {
        selection_.selectExclusive(entity);
    }

    ViewportPanel& getViewportPanel() { return viewportPanel; }
    void* retainedSceneTexture = nullptr;
    void* retainedAssetTexture = nullptr;
    bool renderingAssetView = false;
    [[nodiscard]] AssetViewerPanel& getAssetViewerPanel() noexcept {
        return assetViewerPanel_;
    }
    [[nodiscard]] const AssetViewerPanel& getAssetViewerPanel() const noexcept {
        return assetViewerPanel_;
    }
    [[nodiscard]] Iridium::RenderExtent requestedRenderExtent() const noexcept {
        const auto scene = viewportPanel.requestedRenderExtent;
        const auto asset = assetViewerPanel_.requestedRenderExtent;
        return assetDocuments_.active() ? Iridium::RenderExtent{
            scene.width > asset.width ? scene.width : asset.width,
            scene.height > asset.height ? scene.height : asset.height} : scene;
    }
    [[nodiscard]] Iridium::ViewportGridOverlay viewportGridOverlay(
        const glm::mat4& view, const glm::mat4& projection) const noexcept;
    [[nodiscard]] Iridium::EditorAssetDocumentService& assetDocuments() noexcept {
        return assetDocuments_;
    }
    [[nodiscard]] const Iridium::EditorAssetDocumentService&
        assetDocuments() const noexcept { return assetDocuments_; }

    void setDebugView(Iridium::RenderDebugView view);
    [[nodiscard]] Iridium::RenderDebugView getDebugView() const;
    void drawColorValidationOverlay() const;
    [[nodiscard]] bool consumeOutputSettings(EditorOutputSettings& settings);
    // M9c C3: File > Save Screenshot or the viewport button, once per click.
    [[nodiscard]] bool consumeScreenshotRequest() noexcept;
    void setScreenshotStatus(std::string status);
    // Edit > Preferences: the edited preferences, once per edit.
    [[nodiscard]] bool consumePreferences(Iridium::EditorPreferences& preferences);
    void setPreferences(const Iridium::EditorPreferences& preferences);
    // M9d D2c: Edit > Display Calibration. The application's report replaces the
    // window's copy; an edited calibration is handed back once per edit.
    void setDisplayCalibrationStatus(Iridium::DisplayCalibrationStatus status);
    [[nodiscard]] bool consumeDisplayCalibration(Iridium::DisplayCalibration& calibration);
    // The calibration screen: its session, and its controls (drawn instead of the
    // editor UI while the session is open).
    [[nodiscard]] const Iridium::DisplayCalibrationSession& displayCalibrationSession()
        const noexcept { return uiState.displayCalibration.session; }
    [[nodiscard]] float displayCalibrationReportedPeakNits() const noexcept {
        return uiState.displayCalibration.status.reportedPeakNits;
    }
    void drawDisplayCalibrationScreen();
    [[nodiscard]] int layeredInterfaceOverride() const noexcept { return uiState.layeredInterfaceOverride; }
    // M9c C3: the output LUT settings (startup) and status (each publication).
    void setOutputLutSettings(Iridium::OutputLutMode mode, Iridium::DisplayPeakSource source,
        bool academyExactGamutEdge);
    void setOutputLutStatus(std::string displayStatus, std::string lutStatus,
        float windowsPeakNits, float edidPeakNits);
    void setOutputOperatorSettings(Iridium::Color::OutputOperator outputOperator,
        const Iridium::NeutralOperatorSettings& neutral, const Iridium::Color::ColorGrade& grade);
    void setOutputDitherSettings(const Iridium::OutputDitherSettings& dither) {   // M9c C6
        uiState.outputSettings.dither = dither;
    }
    void setColorObserver(Iridium::Color::StandardObserver observer) {   // M9d D4
        uiState.outputSettings.colorObserver = observer;
    }
    void setThinFilmSettings(bool enabled, float strength, bool legacyCosine) {   // M9d D5
        uiState.outputSettings.thinFilm = enabled;
        uiState.outputSettings.thinFilmStrength = strength;
        uiState.outputSettings.thinFilmLegacyCosine = legacyCosine;
    }
    void setDispersionSettings(bool enabled, float strength, int samples,
        int staticSamples) {   // M9d D6
        uiState.outputSettings.dispersion = enabled;
        uiState.outputSettings.dispersionStrength = strength;
        uiState.outputSettings.dispersionSamples = samples;
        uiState.outputSettings.dispersionStaticSamples = staticSamples;
    }
    void setEmissiveBalance(float strength) {   // M9d D7
        uiState.outputSettings.emissiveBalance = strength;
    }
    [[nodiscard]] bool freezeGeometryCulling() const noexcept {   // M8b.8
        return uiState.outputSettings.freezeGeometryCulling;
    }
    void setGeometryPath(Iridium::GeometryPath path) {   // M8b.6
        uiState.outputSettings.geometryPath = path;
    }
    void setGeometryPageBudget(uint32_t mebibytes) {   // M8b.4
        uiState.outputSettings.geometryPageBudgetMiB = mebibytes;
        uiState.outputSettings.geometryPageBudgetActiveMiB = mebibytes;
    }
    void setGeometryDetail(float errorPixels, float shadowErrorTexels, bool virtualized) {   // M8
        uiState.outputSettings.geometryErrorPixels = errorPixels;
        uiState.outputSettings.geometryShadowErrorTexels = shadowErrorTexels;
        uiState.outputSettings.geometryVirtualized = virtualized;
    }
    void setOutputTransportStatus(
        Iridium::Color::OutputTransport requested,
        Iridium::Color::OutputTransport effective,
        const std::array<bool, 3>& supported,
        std::string diagnostic);
    void setAntiAliasingStatus(Iridium::AntiAliasingMode active, std::string diagnostic);
    void setTemporalAntiAliasingTuning(const Iridium::TemporalAntiAliasingTuning& tuning);
    void setBloomStatus(const Iridium::BloomSettings& active, std::string diagnostic);
    void setMotionBlurStatus(const Iridium::MotionBlurSettings& active, std::string diagnostic);
    void setDepthOfFieldStatus(const Iridium::DepthOfFieldSettings& active, std::string diagnostic);
    void setLensEffectsStatus(const Iridium::LensEffectsSettings& active, std::string diagnostic);
    void setTextureAnisotropyStatus(uint32_t requested, uint32_t effective, std::string diagnostic);
    void setExposureStatus(Iridium::ExposureMode mode,
        const Iridium::AutoExposureSettings& settings, std::string diagnostic);
    [[nodiscard]] bool consumeShadowSettings(
        Iridium::ProjectShadowSettings& settings);
    [[nodiscard]] bool consumeReflectionProbeSettings(
        Iridium::ProjectReflectionProbeSettings& settings);

    int currentRenderMode = 0;
    ImGuizmo::OPERATION currentGizmoOperation = ImGuizmo::TRANSLATE;

private:
    Iridium::EditorSelectionState selection_;
    Iridium::EditorAssetViewerRegistry assetViewerRegistry_;
    Iridium::EditorAssetDocumentService assetDocuments_;
    Iridium::EditorTransformSettings transformSettings_;
    AssetViewerPanel assetViewerPanel_;
    EditorUIState uiState;
    ViewportPanel viewportPanel;
    ImGuiStyle baseEditorStyle_;
    bool editorStyleCaptured_ = false;
    float editorUiScale_ = 1.0f;
    Iridium::CpuProfiler* cpuProfiler_ = nullptr;
    Iridium::EditorTransactionService* transactionService_ = nullptr;
    std::unique_ptr<Iridium::EditorSceneCommandService> sceneCommands_;

    // The list of active editor panels
    std::vector<std::unique_ptr<EditorPanel>> panels;
    class DisplayCalibrationPanel* displayCalibrationPanel_ = nullptr;   // owned by panels
};
