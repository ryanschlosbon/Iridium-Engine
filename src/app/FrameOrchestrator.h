#pragma once

// M7R R5a.4 (design section 3.1): the frame loop. It owns the main loop and the
// frame context, the profiler and allocation frames, the observer's frame
// phases, input routing, the per-frame order of asset integration, transforms,
// extraction and the editor build (design section 3.2), beginFrame /
// submitFrame / endFrame, the editor's frame requests (apply), and swapchain,
// output-transport and scene-extent changes. No ImGui.

#ifndef GLM_FORCE_DEPTH_ZERO_TO_ONE
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#endif
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "app/ColorLutLibrary.h"
#include "app/ApplicationConfig.h"
#include "app/FrameObserver.h"
#include "app/FrameRatePacer.h"
#include "app/OutputLutService.h"
#include "platform/DisplayCapabilities.h"
#include "app/OutputScreenshots.h"
#include "editor/EditorFrameRequests.h"
#include "editor/ViewportRenderExtent.h"
#include "extraction/PostProcessResolve.h"
#include "extraction/ViewCameraResolve.h"
#include "renderer/color/OutputTransformConfig.h"
#include "renderer/rhi/IRenderBackend.h"
#include "renderer/rhi/RenderBackendRuntimeInfo.h"
#include "renderer/rhi/RenderFrame.h"
#include "scene/SceneWorld.h"
#include "platform/PreciseWait.h"
#include "scene/systems/TransformSystem.h"

namespace Iridium {

    class AssetIntegration;
    namespace Tasks { class TaskSystem; }
    class CpuProfiler;
    class EditorHost;
    class EngineLog;
    class RenderExtractor;

    // The Application's state the frame loop drives. References stay valid for
    // the orchestrator's lifetime.
    struct FrameOrchestratorContext {
        ApplicationConfig& config;
        CpuProfiler& profiler;
        // Its Periodic work runs on the frame tick; its counters are recorded
        // per profiled frame (M7R R5b.2).
        Tasks::TaskSystem& tasks;
        EngineLog& log;
        IFrameObserver* observer = nullptr;
        // Set by Application::run before the window exists.
        const AppRunPolicy& policy;
        SceneWorld& scene;
        AppCamera& camera;
        IAppControl& control;
        RenderExtractor& extractor;
        AssetIntegration& assets;
        EditorHost& editor;
    };

    class FrameOrchestrator final : private IRenderFrameStageObserver {
    public:
        explicit FrameOrchestrator(const FrameOrchestratorContext& context);

        FrameOrchestrator(const FrameOrchestrator&) = delete;
        FrameOrchestrator& operator=(const FrameOrchestrator&) = delete;

        // --- Startup (Application::initWindow / initRenderer) ---
        // Routes the window's resize, cursor, scroll and button callbacks here.
        void installWindowCallbacks(GLFWwindow* window);
        // Right after the backend's init: adopts its render extent.
        void adoptBackend(IRenderBackend& backend);
        // Reads the backend's output-transport state and shows it in the editor.
        void refreshOutputTransportStatus();
        // M9.8c: writes the Project Settings file once edits have settled
        // (force: now, e.g. at shutdown). No-op without a settings path.
        // Edited editor preferences are written the same way.
        void flushProjectSettings(bool force);
        // The ACES output LUT for the effective output transport.
        void initializeOutputTransformLut();

        // Runs frames until the window closes or --frame-limit is reached.
        void run();

        // --- IAppControl (delegated by the Application) ---
        OutputTransportSwitchResult switchOutputTransport(
            Color::OutputTransport requested);
        [[nodiscard]] bool resizeSceneExtent(RenderExtent requested,
            std::string& diagnostic);
        [[nodiscard]] RenderExtent renderExtent() const noexcept {
            return renderExtent_;
        }

        // --- Run state (the run snapshot) ---
        [[nodiscard]] bool measurementStarted() const noexcept {
            return measurementStarted_;
        }
        [[nodiscard]] uint64_t measuredFrameCount() const noexcept {
            return measuredFrameCount_;
        }
        [[nodiscard]] uint64_t measurementWallNanoseconds() const noexcept {
            return measurementWallNanoseconds_;
        }

        // Cleanup, before the backend: frees the output LUT.
        void releaseOutputTransformLut();

    private:
        // GLFW callbacks must be static.
        static void mouse_callback(GLFWwindow* window, double xposIn, double yposIn);
        static void scroll_callback(GLFWwindow* window, double xoffset, double yoffset);
        static void mouse_button_callback(GLFWwindow* window, int button, int action, int mods);
        static void framebufferResizeCallback(GLFWwindow* window, int width, int height);

        void drawFrame(AppFrameContext& frame);
        // The only runtime-configuration writes the editor causes.
        void applyEditorFrameRequests(const EditorFrameRequests& requests);
        void processInput(GLFWwindow* window);
        void recreateSwapchain();
        void replaceOutputTransformLut(Color::OutputTransport effectiveTransport);
        // M9c C3: the output LUT service (pinned or generated for the display).
        void requestOutputLut();
        void publishOutputLut();
        [[nodiscard]] OutputLutRequest baseOutputLutRequest() const;
        // M9c C5b: the volume / camera grade parameters for this frame's resolved grade
        // (C5c: and its look LUT atlas).
        void updateVolumeGrade(const Color::ColorGrade& volumeGrade,
            const std::shared_ptr<const Color::ColorLut>& lut);
        // M9c C5c: the project and volume grades' look LUTs (loads, arrivals).
        void refreshColorLuts();
        // M9c C5e: settled-grade folding. A volume / camera grade unchanged for
        // VolumeGradeSettleFrames frames is baked into a second output table
        // (op(G_project(G_volume(x)))); once ready, that table is bound and the
        // per-pixel grade turns off at the same frame boundary. The base table stays
        // resident, so a changing grade unfolds at once (rebind, per-pixel back on).
        void updateVolumeGradeFolding();
        void unfoldVolumeGrade(bool rebindBase);
        void refreshDisplayCapabilities();
        void refreshDisplayCapabilitiesIfDue();
        // The peak the output is built for (resolvedDisplay_: the calibration
        // profile's when one applies, else the "Peak from" choice).
        [[nodiscard]] float effectivePeakNits() const;
        // M9d D2b: the peak from the "Peak from" choice alone, and its source.
        [[nodiscard]] float basePeakNits(DisplayValueSource& source) const;
        // Chooses the calibration profile for the display the window is on and
        // resolves every display value (command line, then profile, then the
        // existing sources). Called when the display, the settings or the
        // calibration change, never per frame.
        void resolveDisplaySettings();
        // M9d D2c: tells the editor about the display and the calibration in use.
        void publishDisplayCalibrationStatus();
        void publishOutputTransportStatus();
        // M9.2c: between frames, from an editor request.
        void switchAntiAliasing(AntiAliasingMode requested);
        // M9.4: between frames; true when the graph was rebuilt.
        bool switchBloom(const BloomSettings& requested);
        bool switchMotionBlur(const MotionBlurSettings& requested);   // M9c C7
        bool switchDepthOfField(const DepthOfFieldSettings& requested);   // M9c C8
        bool switchLensEffects(const LensEffectsSettings& requested);   // M9c C9
        // M7-AF: between frames; never changes the graph.
        void switchTextureAnisotropy(uint32_t requested);
        // Applies an editor exposure request; returns whether the graph changed.
        bool switchExposure(ExposureMode mode, const AutoExposureSettings& settings);

        // IRenderFrameStageObserver
        void onRenderFrameStage(RenderFrameStage stage) override;

        // M9c C3: File > Save Screenshot (and AppFrameRequests::outputScreenshot).
        void requestScreenshot();
        void reportScreenshot(const OutputScreenshotResult& result);

        ApplicationConfig& config_;
        CpuProfiler& cpuProfiler_;
        Tasks::TaskSystem& tasks_;
        EngineLog& engineLog_;
        IFrameObserver* observer_ = nullptr;
        const AppRunPolicy& policy_;
        SceneWorld& sceneWorld_;
        Registry& registry;
        AppCamera& camera_;
        IAppControl& control_;
        RenderExtractor& extractor_;
        AssetIntegration& assets_;
        EditorHost& editorHost_;
        GLFWwindow* window = nullptr;
        IRenderBackend* renderBackend = nullptr;

        bool framebufferResized = false;
        // Per-frame requests an observer may make; reset before PreSceneUpdate.
        AppFrameRequests frameRequests_{};
        TransformSystem transformSystem;
        // M9c C1c: post-process volumes, resolved once per scene view.
        PostProcessResolver postResolver_;
        // M9c C1b: the camera entity the scene view renders through (null: the
        // free camera), and a revision advanced whenever it changes.
        Entity lastViewCamera_{};
        uint64_t viewSourceRevision_ = 0;
        std::vector<Entity> changedTransformEntities_;
        uint64_t changedTransformsThisFrame_ = 0;

        // --- OUTPUT ---
        TextureHandle outputTransformLut; // The application-owned output LUT.
        std::unique_ptr<OutputLutService> outputLuts_;
        TextureHandle volumeGradeTexture_;   // M9c C5b (none: no volume grade)
        Color::ColorGrade volumeGrade_{};    // the grade it holds
        Color::ColorGrade resolvedVolumeGrade_{};   // the last frame's resolve
        // M9c C5c: look LUTs. Lookups run when a grade's LUT changes, when a load
        // finishes, and about every two seconds while a named LUT is missing.
        ColorLutLibrary colorLuts_;
        AssetGuid projectLutGuid_{};
        AssetGuid volumeLutGuid_{};
        std::shared_ptr<const Color::ColorLut> projectLut_;
        std::shared_ptr<const Color::ColorLut> volumeLut_;
        std::shared_ptr<const Color::ColorLut> volumeGradeLut_;   // the uploaded one
        TextureHandle volumeLutTexture_{};
        uint32_t lutLookupCountdown_ = 0;
        // M9c C5e: settled-grade folding (state above updateVolumeGradeFolding).
        static constexpr uint32_t VolumeGradeSettleFrames = 30;
        std::unique_ptr<OutputLutService> foldedLuts_;
        TextureHandle foldedTable_{};             // bound while folded
        bool volumeGradeFolded_ = false;
        Color::ColorGrade foldedGrade_{};
        std::shared_ptr<const Color::ColorLut> foldedLut_;
        Color::ColorGrade settleGrade_{};
        std::shared_ptr<const Color::ColorLut> settleLut_;
        uint32_t settledFrames_ = 0;
        OutputLutShape baseLutShape_{};           // the base table's shape (rebind)
        std::optional<Platform::DisplayCapabilities> displayCapabilities_;
        ResolvedDisplay resolvedDisplay_{};
        std::string activeDisplayProfile_;   // empty: none
        DisplayProfileChoice activeDisplayProfileChoice_ = DisplayProfileChoice::None;
        // M9d D2c: the calibration screen's draft, applied as a preview while set,
        // and the test pattern it (or --display-test-pattern) asks for this frame.
        std::optional<DisplayProfile> displayPreviewProfile_;
        DisplayCalibrationPattern calibrationPattern_{};
        // An edited calibration waiting to be saved (debounced like preferences).
        std::optional<std::chrono::steady_clock::time_point> calibrationChangedAt_;
        std::chrono::steady_clock::time_point lastDisplayQuery_{};
        std::string displayStatus_;
        std::string outputLutStatus_;
        Color::OutputTransport outputTransformLutTransport_ =
            Color::OutputTransport::SdrSrgb;
        std::optional<Color::OutputTransport> pendingOutputTransport_;
        std::optional<AntiAliasingMode> pendingAntiAliasing_;
        std::optional<BloomSettings> pendingBloom_;
        std::optional<MotionBlurSettings> pendingMotionBlur_;   // M9c C7
        std::optional<DepthOfFieldSettings> pendingDepthOfField_;   // M9c C8
        std::optional<LensEffectsSettings> pendingLensEffects_;   // M9c C9
        std::optional<uint32_t> pendingTextureAnisotropy_;
        std::optional<std::chrono::steady_clock::time_point> settingsChangedAt_;
        std::optional<std::chrono::steady_clock::time_point> preferencesChangedAt_;
        struct PendingExposure {
            ExposureMode mode = ExposureMode::Auto;
            AutoExposureSettings settings{};
        };
        std::optional<PendingExposure> pendingExposure_;
        uint64_t outputTransportSwitchCount_ = 0;
        RenderBackendRuntimeInfo renderRuntimeInfo_{};
        RenderExtent renderExtent_{};
        ViewportRenderExtentPolicy viewportExtentPolicy_;
        std::string viewportExtentDiagnostic_;

        // M9c C3: screenshots of the displayed output.
        OutputScreenshots screenshots_;

        // --- MEASUREMENT ---
        float deltaTime = 0.0f;
        uint64_t measuredFrameCount_ = 0;
        uint64_t measurementWallNanoseconds_ = 0;
        bool measurementStarted_ = false;

        // --- FRAME-RATE LIMIT (editor preference; interactive runs only) ---
        FrameRatePacer frameRatePacer_;
        Platform::PreciseWait frameRateWait_;

        // The frame whose observer submit points submitFrame's stage
        // boundaries report (valid while submitFrame runs).
        AppFrameContext* stageFrame_ = nullptr;

        // --- CAMERA INPUT ---
        float yaw = -90.0f;
        float pitch = 0.0f;
        float mouseSensitivity = 0.1f;
        float cameraSpeed = 2.5f;
        float lastX = 1280 / 2.0f;
        float lastY = 720 / 2.0f;
        bool firstMouse = true;
        bool isRightMouseButtonDown = false;
        bool isMiddleMouseButtonDown = false;
    };

} // namespace Iridium
