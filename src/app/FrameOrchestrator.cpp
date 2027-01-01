// M7R R5a.4: code moved from Application.cpp (design section 3.4); see
// FrameOrchestrator.h.
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "app/FrameOrchestrator.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/AssetIntegration.h"
#include "app/DisplayCalibrationFile.h"
#include "app/EditorPreferencesFile.h"
#include "app/ProjectSettingsFile.h"
#include "core/EngineLog.h"
#include "core/ProjectAssetRoots.h"
#include "editor/EditorHost.h"
#include "extraction/RenderExtractor.h"
#include "platform/DisplayCapabilities.h"
#include "scene/Components.h"
#include "core/tasks/TaskSystem.h"
#include "profiling/CpuAllocationProfile.h"
#include "profiling/CpuProfiler.h"
#include "renderer/color/AcesOutputLut.h"

namespace Iridium {

    FrameOrchestrator::FrameOrchestrator(const FrameOrchestratorContext& context)
        : config_(context.config),
          cpuProfiler_(context.profiler),
          tasks_(context.tasks),
          engineLog_(context.log),
          observer_(context.observer),
          policy_(context.policy),
          sceneWorld_(context.scene),
          registry(context.scene.registry()),
          camera_(context.camera),
          control_(context.control),
          extractor_(context.extractor),
          assets_(context.assets),
          editorHost_(context.editor),
          outputLuts_(std::make_unique<OutputLutService>(context.tasks)),
          foldedLuts_(std::make_unique<OutputLutService>(context.tasks)),
          screenshots_(context.tasks,
              ProjectAssetRoots::current().projectRoot() / "out" / "screenshots") {}

    void FrameOrchestrator::installWindowCallbacks(GLFWwindow* window) {
        this->window = window;
        glfwSetWindowUserPointer(window, this);
        glfwSetFramebufferSizeCallback(window, framebufferResizeCallback);
        glfwSetCursorPosCallback(window, mouse_callback);
        glfwSetScrollCallback(window, scroll_callback);
        glfwSetMouseButtonCallback(window, mouse_button_callback);
    }

    void FrameOrchestrator::adoptBackend(IRenderBackend& backend) {
        renderBackend = &backend;
        renderExtent_ = renderBackend->getRenderExtent();
    }

    void FrameOrchestrator::refreshOutputTransportStatus() {
        renderRuntimeInfo_ = renderBackend->getRuntimeInfo();
        publishOutputTransportStatus();
        editorHost_.setAntiAliasingStatus(config_.antiAliasing, {});
        editorHost_.setTemporalAntiAliasingTuning(
            config_.taaTuning.value_or(TemporalAntiAliasingTuning{}));
        editorHost_.setBloomStatus(config_.bloom, {});
        editorHost_.setMotionBlurStatus(config_.motionBlur, {});   // M9c C7
        editorHost_.setDepthOfFieldStatus(config_.depthOfField, {});   // M9c C8
        editorHost_.setLensEffectsStatus(config_.lensEffects, {});   // M9c C9
        editorHost_.setTextureAnisotropyStatus(config_.textureAnisotropy,
            renderRuntimeInfo_.textureAnisotropy, {});
        editorHost_.setExposureStatus(config_.exposureMode,
            config_.autoExposureSettings.value_or(AutoExposureSettings{}), {});
        editorHost_.setEditorPreferences(config_.editorPreferences);
        editorHost_.setOutputLutSettings(config_.outputLutMode, config_.peakSource,
            config_.aces2AcademyExactGamutEdge);   // M9c C3
        editorHost_.setOutputOperatorSettings(config_.outputOperator, config_.neutral,
            config_.grade);   // C4, C5
        editorHost_.setOutputDitherSettings(config_.outputDither);   // C6
        editorHost_.setColorObserver(config_.colorObserver);   // M9d D4
        editorHost_.setThinFilmSettings(config_.thinFilm, config_.thinFilmStrength,
            config_.thinFilmLegacyCosine);   // M9d D5
        editorHost_.setDispersionSettings(config_.dispersion, config_.dispersionStrength,
            config_.dispersionSamples, config_.dispersionStaticSamples);   // M9d D6
        editorHost_.setEmissiveBalance(config_.emissiveBalance);   // M9d D7
        editorHost_.setGeometryDetail(config_.geometryErrorPixels,
            config_.geometryShadowErrorTexels,
            // M8b.6: what this run draws, not what was asked for.
            renderBackend->getCapabilities().virtualizedGeometry);   // M8
        editorHost_.setGeometryPageBudget(config_.geometryPageBudgetMiB);   // M8b.4
        editorHost_.setGeometryPath(config_.geometryPath);   // M8b.6
    }

    void FrameOrchestrator::initializeOutputTransformLut() {
        refreshDisplayCapabilities();
        refreshColorLuts();   // M9c C5c: a grade file's LUT is in the first table
        replaceOutputTransformLut(
            renderRuntimeInfo_.effectiveOutputTransportMode);
    }

    void FrameOrchestrator::releaseOutputTransformLut() {
        if (renderBackend && foldedTable_.isValid()) {
            renderBackend->freeTexture(foldedTable_);
            foldedTable_ = {};
        }
        volumeGradeFolded_ = false;
        if (renderBackend && outputTransformLut.isValid()) {
            renderBackend->freeTexture(outputTransformLut);
            outputTransformLut = {};
        }
        if (renderBackend && (volumeGradeTexture_.isValid() || volumeLutTexture_.isValid())) {
            renderBackend->setOutputVolumeGrade({}, {});
            if (volumeGradeTexture_.isValid()) renderBackend->freeTexture(volumeGradeTexture_);
            if (volumeLutTexture_.isValid()) renderBackend->freeTexture(volumeLutTexture_);
            volumeGradeTexture_ = {};
            volumeLutTexture_ = {};
            volumeGrade_ = {};
            volumeGradeLut_.reset();
        }
    }

    void FrameOrchestrator::refreshColorLuts() {
        const bool arrived = colorLuts_.update(assets_.colorLutPreparation());
        const bool due = lutLookupCountdown_ == 0;
        lutLookupCountdown_ = due ? 240u : lutLookupCountdown_ - 1u;
        const auto resolve = [&](AssetGuid guid, AssetGuid& last,
            std::shared_ptr<const Color::ColorLut>& held) {
            const bool missing = !guid.isNil() && !held;
            if (guid == last && !arrived && !(due && missing)) return;
            last = guid;
            held = colorLuts_.find(guid, config_.fileColorLuts, assets_.catalog(),
                assets_.colorLutPreparation());
        };
        resolve(config_.grade.lut, projectLutGuid_, projectLut_);
        resolve(resolvedVolumeGrade_.lut, volumeLutGuid_, volumeLut_);
    }

    void FrameOrchestrator::updateVolumeGrade(const Color::ColorGrade& volumeGrade,
        const std::shared_ptr<const Color::ColorLut>& lut) {
        // Steady frames compare and return; a change uploads the parameters (512
        // bytes), and a new look LUT its atlas (once per LUT).
        const std::shared_ptr<const Color::ColorLut> useLut =
            volumeGrade.lut.isNil() ? nullptr : lut;
        if (!renderBackend || (volumeGrade == volumeGrade_ && useLut == volumeGradeLut_)) return;
        volumeGrade_ = volumeGrade;
        TextureHandle lutReplacement = volumeLutTexture_;
        if (useLut != volumeGradeLut_) {
            lutReplacement = {};
            if (useLut && useLut->valid()) {
                // The ColorLut atlas: texel (r + size * b, g), RGBA32F.
                const uint32_t n = useLut->size;
                std::vector<float> texels(static_cast<size_t>(n) * n * n * 4);
                for (uint32_t b = 0; b < n; ++b)
                    for (uint32_t g = 0; g < n; ++g)
                        for (uint32_t r = 0; r < n; ++r) {
                            const glm::vec3& v = useLut->node(r, g, b);
                            float* t = &texels[((static_cast<size_t>(g) * n * n) + r + n * b) * 4];
                            t[0] = v.x; t[1] = v.y; t[2] = v.z; t[3] = 0.0f;
                        }
                lutReplacement = renderBackend->allocateTexture(TextureDesc{
                    .width = n * n, .height = n, .format = TextureFormat::RGBA32_SFloat,
                    .usageClass = TextureUsageClass::Sampled2D,
                    .sampler = { .minFilter = FilterMode::Nearest,
                        .magFilter = FilterMode::Nearest,
                        .addressU = SamplerAddressMode::ClampToEdge,
                        .addressV = SamplerAddressMode::ClampToEdge } },
                    std::as_bytes(std::span(texels)));
            }
        }
        volumeGradeLut_ = useLut;
        TextureHandle replacement{};
        if (!volumeGrade.isIdentity()) {
            const Color::GradeShaderParameters parameters =
                Color::ColorGradeFunction(volumeGrade, useLut).shaderParameters();
            replacement = renderBackend->allocateTexture(TextureDesc{
                .width = Color::GradeShaderParameters::TexelCount, .height = 1,
                .format = TextureFormat::RGBA32_SFloat,
                .usageClass = TextureUsageClass::Sampled2D,
                .sampler = { .minFilter = FilterMode::Nearest,
                    .magFilter = FilterMode::Nearest,
                    .addressU = SamplerAddressMode::ClampToEdge,
                    .addressV = SamplerAddressMode::ClampToEdge } },
                std::as_bytes(std::span(parameters.texels)));
        }
        // No drain: frames in flight keep the previous parameters until their slot
        // rebinds; the deletion queue destroys them after their last frame.
        renderBackend->setOutputVolumeGrade(replacement, lutReplacement);
        if (volumeGradeTexture_.isValid()) renderBackend->freeTexture(volumeGradeTexture_);
        if (volumeLutTexture_.isValid() && volumeLutTexture_ != lutReplacement)
            renderBackend->freeTexture(volumeLutTexture_);
        volumeGradeTexture_ = replacement;
        volumeLutTexture_ = lutReplacement;
    }


    void FrameOrchestrator::run() {
        float lastFrameTime = 0.0f;
        uint64_t applicationFrameCount = 0;
        std::chrono::steady_clock::time_point measurementStart{};
        bool measurementStarted = false;

        // --- Added for FPS Tracking ---
        int frameCount = 0;
        float timeAccumulator = 0.0f;

        AppFrameContext frame{
            .config = config_,
            .backend = *renderBackend,
            .profiler = cpuProfiler_,
            .scene = sceneWorld_,
            .camera = camera_,
            .control = control_,
            .requests = frameRequests_,
            .mainModel = assets_.mainModel(),
        };

        while (!glfwWindowShouldClose(window)) {
            // Editor preference: hold the frame start to the limit (interactive
            // runs only; measurement runs have no preferences path).
            if (!config_.editorPreferencesPath.empty()) {
                if (const auto start = frameRatePacer_.nextFrameStart(
                        config_.editorPreferences.activeFrameRateLimit(),
                        std::chrono::steady_clock::now()))
                    frameRateWait_.until(*start);
            }
            const bool isMeasuredFrame = applicationFrameCount >= config_.warmupFrameCount;
            if (isMeasuredFrame && !measurementStarted) {
                measurementStart = std::chrono::steady_clock::now();
                measurementStarted = true;
                measurementStarted_ = true;
            }
            const bool profileFrame = isMeasuredFrame &&
                cpuProfiler_.beginFrame(applicationFrameCount + 1);
            if (profileFrame) {
                beginCpuAllocationFrame();
            }
            {
                CpuScope frameScope(cpuProfiler_, "cpu.frame.total");
                {
                    CpuScope eventScope(cpuProfiler_, "cpu.platform.events");
                    glfwPollEvents();
                }

                // 1. Time & Input
                float currentFrameTime = static_cast<float>(glfwGetTime());
                deltaTime = currentFrameTime - lastFrameTime;
                lastFrameTime = currentFrameTime;

                // --- FPS CALCULATION ---
                frameCount++;
                timeAccumulator += deltaTime;

                // Update the window title once every second
                if (timeAccumulator >= 1.0f) {
                    char title[96]{};
                    const float millisecondsPerFrame = frameCount != 0
                        ? 1000.0f / static_cast<float>(frameCount)
                        : 0.0f;
                    std::snprintf(title, sizeof(title),
                        "Iridium Engine - FPS: %u (%.2f ms/frame)",
                        frameCount, millisecondsPerFrame);
                    glfwSetWindowTitle(window, title);

                    frameCount = 0;
                    timeAccumulator -= 1.0f;
                }

                if (!policy_.deterministicContent) {
                    processInput(window);
                }

                frameRequests_ = {};
                frame.applicationFrameIndex = applicationFrameCount;
                frame.measuredFrameIndex = isMeasuredFrame
                    ? std::optional<uint64_t>(measuredFrameCount_)
                    : std::nullopt;
                frame.outputTransportPending = false;
                if (observer_) {
                    observer_->onFrameBegin(
                        FrameBeginPhase::PreSceneUpdate, frame);
                }

                // Periodic background work (source monitoring) starts on the
                // frame tick (M7R R5b.2); this only submits tasks.
                tasks_.tickPeriodic();

                // 2. Process delayed ECS events (like swapping meshes on the main thread)
                assets_.processMeshSwaps();

                assets_.tickRuntime();

                // 3. Update ECS Systems (Physics, Transforms, Animations)
                // This recalculates all local/world matrices before we extract them.
                {
                    CpuScope transformScope(cpuProfiler_, "cpu.scene.transforms");
                    changedTransformsThisFrame_ = transformSystem.update(
                        registry, &changedTransformEntities_, &tasks_);
                }

                // Observer scene-extent resizes happen here, between frames.
                if (observer_) {
                    observer_->onFrameBegin(
                        FrameBeginPhase::PostSceneUpdate, frame);
                }

                // 4. The frame acquisition must precede UI construction so the
                // viewport texture IDs correspond to the image acquired this frame.
                drawFrame(frame);
            }
            if (profileFrame) {
                const CpuAllocationFrameSample allocationSample =
                    endCpuAllocationFrame();
                cpuProfiler_.recordCounter("allocation.cpp.calls",
                    allocationSample.allocationCount);
                cpuProfiler_.recordCounter("allocation.cpp.bytes",
                    allocationSample.requestedBytes);
                // M7R R5b.2: allocations of every other thread during the frame
                // (task workers outside frame-critical work, the I/O thread);
                // not part of the steady-frame invariant.
                cpuProfiler_.recordCounter("allocation.cpp.background.calls",
                    allocationSample.backgroundAllocationCount);
                cpuProfiler_.recordCounter("allocation.cpp.background.bytes",
                    allocationSample.backgroundRequestedBytes);
            }
            // task.frame.count, task.frame.start_latency_us, task.background.active
            // (recorded only into a profiled frame; the statistics reset every
            // frame either way).
            tasks_.recordFrameCounters(cpuProfiler_);
            if (profileFrame) {
                (void)cpuProfiler_.endFrame();
            }

            ++applicationFrameCount;
            if (isMeasuredFrame) {
                ++measuredFrameCount_;
            }
            if (config_.frameLimit != 0 && measuredFrameCount_ >= config_.frameLimit) {
                glfwSetWindowShouldClose(window, GLFW_TRUE);
            }
        }

        // M9c C3: a screenshot still being written finishes before shutdown.
        if (!screenshots_.idle())
            if (const auto result = screenshots_.finish(*renderBackend))
                reportScreenshot(*result);

        if (measurementStarted) {
            measurementWallNanoseconds_ = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - measurementStart).count());
        }
    }

    void FrameOrchestrator::onRenderFrameStage(RenderFrameStage stage) {
        switch (stage) {
        case RenderFrameStage::DirectionalShadows:
        case RenderFrameStage::SpotShadows:
        case RenderFrameStage::PointShadows:
        case RenderFrameStage::ReflectionProbeCaptures:
        case RenderFrameStage::Lighting:
            extractor_.onRenderFrameStage(stage);
            break;
        case RenderFrameStage::SceneLinearComplete:
            // Scene-linear captures read the lit scene here.
            if (observer_)
                observer_->onFrameSubmit(FrameSubmitPoint::SceneLinearReady,
                    *stageFrame_);
            break;
        case RenderFrameStage::OutputComplete:
            // Final-output captures read the output target before the UI pass.
            if (observer_)
                observer_->onFrameSubmit(FrameSubmitPoint::OutputReady,
                    *stageFrame_);
            break;
        }
    }

    void FrameOrchestrator::requestScreenshot() {
        std::string diagnostic;
        if (!screenshots_.request(diagnostic))
            reportScreenshot({ .succeeded = false, .message = diagnostic });
    }

    void FrameOrchestrator::reportScreenshot(const OutputScreenshotResult& result) {
        if (result.succeeded) engineLog_.info("editor.screenshot", result.message);
        else engineLog_.warning("editor.screenshot", result.message);
        editorHost_.setScreenshotStatus(result.message);
        std::string files;
        for (const std::filesystem::path& file : result.files)
            files += (files.empty() ? "\"" : ",\"") + file.generic_string() + "\"";
        std::cout << "IRIDIUM_SCREENSHOT {\"succeeded\":"
            << (result.succeeded ? "true" : "false") << ",\"files\":[" << files
            << "]}\n" << result.message << std::endl;
    }

    void FrameOrchestrator::applyEditorFrameRequests(
        const EditorFrameRequests& requests) {
        if (requests.saveScreenshot) requestScreenshot();
        if (requests.output) {
            const EditorOutputSettings& outputSettings = *requests.output;
            if (outputSettings.transport != config_.outputTransport) {
                config_.outputTransport = outputSettings.transport;
                pendingOutputTransport_ = outputSettings.transport;
            }
            if (outputSettings.antiAliasing != config_.antiAliasing)
                pendingAntiAliasing_ = outputSettings.antiAliasing;
            if (outputSettings.taaTuning !=
                    config_.taaTuning.value_or(TemporalAntiAliasingTuning{})) {
                config_.taaTuning = outputSettings.taaTuning;
                renderBackend->setTemporalAntiAliasingTuning(outputSettings.taaTuning);
            }
            if (outputSettings.bloom != config_.bloom)
                pendingBloom_ = outputSettings.bloom;
            if (outputSettings.motionBlur != config_.motionBlur)   // M9c C7
                pendingMotionBlur_ = outputSettings.motionBlur;
            if (outputSettings.depthOfField != config_.depthOfField)   // M9c C8
                pendingDepthOfField_ = outputSettings.depthOfField;
            if (outputSettings.lensEffects != config_.lensEffects)   // M9c C9
                pendingLensEffects_ = outputSettings.lensEffects;
            if (outputSettings.textureAnisotropy != config_.textureAnisotropy)
                pendingTextureAnisotropy_ = outputSettings.textureAnisotropy;
            if (outputSettings.exposureMode != config_.exposureMode ||
                outputSettings.autoExposure !=
                    config_.autoExposureSettings.value_or(AutoExposureSettings{}))
                pendingExposure_ = PendingExposure{ outputSettings.exposureMode,
                    outputSettings.autoExposure };
            config_.manualExposureEv = outputSettings.manualExposureEv;
            config_.paperWhiteNits = outputSettings.paperWhiteNits;
            config_.peakNits = outputSettings.peakNits;
            config_.outputLutMode = outputSettings.outputLutMode;   // M9c C3
            config_.peakSource = outputSettings.peakSource;
            config_.aces2AcademyExactGamutEdge = outputSettings.aces2AcademyExactGamutEdge;
            // M9c C4: ACES 2 <-> Iridium Neutral is a table rebake (both sample the
            // LUT); the shader-only operators stay a launch-time choice.
            if (Color::bakesToOutputLut(config_.outputOperator) &&
                Color::bakesToOutputLut(outputSettings.outputOperator))
                config_.outputOperator = outputSettings.outputOperator;
            config_.neutral = outputSettings.neutral;
            resolveDisplaySettings();   // the peak source or reference white may have changed
            config_.grade = Color::sanitised(outputSettings.grade);   // M9c C5
            config_.outputDither = outputSettings.dither;   // M9c C6
            config_.colorObserver = outputSettings.colorObserver;   // M9d D4
            config_.thinFilm = outputSettings.thinFilm;   // M9d D5
            config_.thinFilmStrength = outputSettings.thinFilmStrength;
            config_.thinFilmLegacyCosine = outputSettings.thinFilmLegacyCosine;
            config_.dispersion = outputSettings.dispersion;   // M9d D6
            config_.dispersionStrength = outputSettings.dispersionStrength;
            config_.dispersionSamples = outputSettings.dispersionSamples;
            config_.dispersionStaticSamples = outputSettings.dispersionStaticSamples;
            config_.emissiveBalance = outputSettings.emissiveBalance;   // M9d D7
            // M8b.4: saved with the project; the pool is sized at start.
            config_.geometryPageBudgetMiB = outputSettings.geometryPageBudgetMiB;
            config_.geometryPath = outputSettings.geometryPath;   // M8b.6
            if (outputSettings.geometryErrorPixels != config_.geometryErrorPixels ||
                outputSettings.geometryShadowErrorTexels !=
                    config_.geometryShadowErrorTexels) {   // M8
                config_.geometryErrorPixels = outputSettings.geometryErrorPixels;
                config_.geometryShadowErrorTexels = outputSettings.geometryShadowErrorTexels;
                renderBackend->setGeometryDetail(config_.geometryErrorPixels,
                    config_.geometryShadowErrorTexels);
            }
        }
        if (requests.shadows) {
            ProjectShadowSettings shadowSettings = *requests.shadows;
            // Resolution is immutable for the active backend allocation;
            // every remaining project policy applies on the next frame.
            shadowSettings.directionalResolution =
                config_.shadowSettings.directionalResolution;
            shadowSettings.spotAtlasResolution =
                config_.shadowSettings.spotAtlasResolution;
            shadowSettings.pointPool256Capacity =
                config_.shadowSettings.pointPool256Capacity;
            shadowSettings.pointPool512Capacity =
                config_.shadowSettings.pointPool512Capacity;
            shadowSettings.pointPool1024Capacity =
                config_.shadowSettings.pointPool1024Capacity;
            config_.shadowSettings = shadowSettings;
        }
        if (requests.probes) {
            const ProjectReflectionProbeSettings& probeSettings =
                *requests.probes;
            config_.reflectionProbeSettings = probeSettings;
            extractor_.configureProbeCaptures(probeSettings);
            renderBackend->configureReflectionProbeCaptures(
                probeSettings);
        }
        // M9d D2c: an edited calibration is adopted at once and saved when it settles;
        // the calibration screen's draft previews while its scene steps are open.
        const bool previewChanged = requests.calibrationPreview != displayPreviewProfile_;
        if (requests.displayCalibration || previewChanged) {
            if (requests.displayCalibration) {
                config_.displayCalibration = std::move(*requests.displayCalibration);
                if (!config_.displayCalibrationPath.empty())
                    calibrationChangedAt_ = std::chrono::steady_clock::now();
            }
            displayPreviewProfile_ = requests.calibrationPreview;
            resolveDisplaySettings();
        }
        calibrationPattern_ = requests.calibrationPattern.active ? requests.calibrationPattern
            : config_.displayTestPattern;
        if (requests.preferences && !config_.editorPreferencesPath.empty() &&
            *requests.preferences != config_.editorPreferences) {
            config_.editorPreferences = *requests.preferences;
            preferencesChangedAt_ = std::chrono::steady_clock::now();
        }
        // M9.8c: persist after the edits settle (switches apply at the frame end).
        if (!config_.projectSettingsPath.empty() &&
            (requests.output || requests.shadows || requests.probes))
            settingsChangedAt_ = std::chrono::steady_clock::now();
    }

    void FrameOrchestrator::flushProjectSettings(bool force) {
        if (preferencesChangedAt_ && (force ||
                std::chrono::steady_clock::now() - *preferencesChangedAt_ >=
                    std::chrono::milliseconds(500))) {
            preferencesChangedAt_.reset();
            std::string diagnostic;
            if (!saveEditorPreferences(config_.editorPreferencesPath,
                    config_.editorPreferences, diagnostic))
                std::cerr << "Editor preferences not saved: " << diagnostic << '\n';
        }
        if (calibrationChangedAt_ && (force ||
                std::chrono::steady_clock::now() - *calibrationChangedAt_ >=
                    std::chrono::milliseconds(500))) {
            calibrationChangedAt_.reset();
            std::string diagnostic;
            if (!saveDisplayCalibration(config_.displayCalibrationPath,
                    config_.displayCalibration, diagnostic))
                std::cerr << "Display calibration not saved: " << diagnostic << '\n';
        }
        // At shutdown an interactive project without the file gets one, so the
        // project's settings are always on disk (and can be committed).
        const bool create = force && !config_.projectSettingsPath.empty() &&
            !std::filesystem::exists(config_.projectSettingsPath);
        if (!settingsChangedAt_ && !create) return;
        if (!force && std::chrono::steady_clock::now() - *settingsChangedAt_ <
                std::chrono::milliseconds(500))
            return;
        settingsChangedAt_.reset();
        std::string diagnostic;
        if (!saveProjectSettings(config_.projectSettingsPath, config_, diagnostic))
            std::cerr << "Project settings not saved: " << diagnostic << '\n';
    }

    void FrameOrchestrator::drawFrame(AppFrameContext& frame) {
        const uint64_t applicationFrameIndex = frame.applicationFrameIndex;
        const EditorViewSelection viewSelection =
            editorHost_.chooseView(policy_.fullscreenScenePresentation);
        const bool dualViews = viewSelection.dualViews;
        const uint32_t renderView = viewSelection.renderView;
        {
        CpuScope finalizeScope(cpuProfiler_, "cpu.probe.capture.finalize");
        for (const ReflectionProbeCaptureCompletion& completion :
                renderBackend->finalizeReflectionProbeCaptures()) {
            extractor_.markCapturePublished(completion);
            assets_.publishCaptureCompletion(completion);
        }
        }
        const std::map<AssetGuid, LoadedEnvironmentAsset>& loadedEnvironments =
            assets_.loadedEnvironments();
        // Light and probe extraction run before beginFrame; their packets stay
        // valid until the frame is released after submitFrame.
        SceneWorld* const previewLightingWorld =
            editorHost_.previewLightingWorld();
        extractor_.setColorObserver(config_.colorObserver);   // M9d D4
        renderBackend->setMaterialProjectSettings({
            .observer = config_.colorObserver,
            .thinFilmStrength = config_.thinFilm ? config_.thinFilmStrength : 0.0f,
            .thinFilmLegacyCosine = config_.thinFilmLegacyCosine,
            .dispersionStrength = config_.dispersion ? config_.dispersionStrength : 0.0f,
            .dispersionSamples = config_.dispersionSamples,
            .dispersionStaticSamples = config_.dispersionStaticSamples,
            .emissiveBalance = config_.emissiveBalance,
        });   // M9d D4, D5, D6, D7
        extractor_.prepareLightsAndProbes(
            previewLightingWorld ? *previewLightingWorld : sceneWorld_,
            loadedEnvironments);
        assets_.processMaterialPreviews(editorHost_.assetDocuments());
        extractor_.prepareGpuScenePublication(editorHost_.selectedEntity(),
            changedTransformEntities_);
        const GpuScenePackedTables* const gpuSceneFrame =
            extractor_.gpuSceneFrame();
        // Descriptor publication waits for old users and must precede acquisition.
        // Keep the authored scene environment identity separate from this binding.
        const EnvironmentLightingHandles desiredEnvironment =
            editorHost_.selectViewEnvironment(assets_.environmentLighting(),
                applicationFrameIndex);
        if (desiredEnvironment.isValid() && desiredEnvironment != renderBackend->getEnvironmentLighting())
            renderBackend->setEnvironmentLighting(desiredEnvironment);
        editorHost_.prepareRetainedViews(dualViews, renderView);
        // If the window was resized, OR acquire requests a swapchain rebuild:
        if (framebufferResized || renderBackend->beginFrame() == FrameStatus::RecreateSwapchain) {
            framebufferResized = false;
            extractor_.releaseFrame();
            recreateSwapchain();
            return;
        }
        if (gpuSceneFrame) renderBackend->publishGpuScene(*gpuSceneFrame);
        const GpuSceneUploadTelemetry gpuSceneUpload =
            renderBackend->frameTelemetry().gpuSceneUpload;
        cpuProfiler_.recordCounter("gpu_scene.upload.bytes",
            gpuSceneUpload.bytes);
        cpuProfiler_.recordCounter("gpu_scene.upload.ranges",
            gpuSceneUpload.ranges);
        if (observer_) {
            observer_->onFrameBegin(FrameBeginPhase::BackendFrameOpened, frame);
        }

        // --- 1. CLEAR THE QUEUES ---
        extractor_.clearQueues();

        const float aspect = renderExtent_.height != 0
            ? static_cast<float>(renderExtent_.width) /
                static_cast<float>(renderExtent_.height)
            : 16.0f / 9.0f;
        // The previous-frame editor state that extraction reads before the
        // editor is built (design section 3.2, step 4).
        const EditorViewState preBuildView =
            editorHost_.viewState(aspect, renderExtent_, measuredFrameCount_);
        // --- 2. GET CAMERA DATA ---
        // M9c C1b: the free camera, or the active scene camera when the viewport
        // views through it (falling back to the free camera when there is none).
        RenderCamera renderCamera{
            .position = camera_.position,
            .front = camera_.front,
            .up = camera_.up,
            .verticalFovDegrees = camera_.verticalFovDegrees,
            .nearPlane = camera_.nearPlane,
            .farPlane = camera_.farPlane,
            .lensShift = camera_.lensShift,
        };
        Entity viewCamera{};
        const Entity active = selectActiveCamera(sceneWorld_);
        if (preBuildView.viewThroughSceneCamera) {
            const auto* transforms = registry.findPool<TransformComponent>();
            if (!active.isNull() && transforms && transforms->has(active) &&
                renderCameraFromEntity(registry.getComponent<CameraComponent>(active),
                    transforms->get(active).worldMatrix, renderCamera))
                viewCamera = active;
        }
        // A change of view source cuts view history (TAA must not blend two views).
        if (viewCamera != lastViewCamera_) {
            lastViewCamera_ = viewCamera;
            ++viewSourceRevision_;
        }
        extractor_.beginView(preBuildView, renderCamera, aspect);

        EditorFrameRequests editorRequests = editorHost_.build({
            .registry = &registry,
            .cameraPosition = renderCamera.position,
            .cameraFront = renderCamera.front,
            .cameraUp = renderCamera.up,
            .verticalFovDegrees = renderCamera.verticalFovDegrees,
            .nearPlane = renderCamera.nearPlane,
            .farPlane = renderCamera.farPlane,
            .aspect = aspect,
            .renderExtent = renderExtent_,
            .measuredFrameCount = measuredFrameCount_,
            .fullscreenScenePresentation = policy_.fullscreenScenePresentation,
            .colorValidationOverlay = policy_.colorValidationOverlay,
            .activeSceneCamera = active,
            .viewedSceneCamera = viewCamera,
        });
        applyEditorFrameRequests(editorRequests);
        // M9c C3: a queued screenshot reads back a frame of the scene view.
        if (frameRequests_.outputScreenshot) requestScreenshot();
        if (!screenshots_.idle())
            screenshots_.onFrameOpen(*renderBackend, renderView == 0, {
                .outputOperator = config_.outputOperator,
                .exposureMode = config_.exposureMode,
                .manualExposureEv = config_.manualExposureEv,
                .antiAliasing = config_.antiAliasing,
                .bloom = config_.bloom.enabled,
                .applicationFrameIndex = applicationFrameIndex,
            });
        // The editor state after this frame's build: what extraction reads.
        const EditorViewState& view = editorRequests.view;
        extractor_.finalizeView(view, {
            .renderExtent = renderExtent_,
            .sceneEnvironmentSettings = assets_.sceneEnvironmentSettings(),
            .manualExposureEv = config_.manualExposureEv,
            .paperWhiteNits = config_.paperWhiteNits,
            .peakNits = effectivePeakNits(),
            // A black level in use (above 0) replaces Windows' report in the HDR10
            // metadata; at 0 the report stands, so the pinned route is unchanged.
            .blackNits = resolvedDisplay_.adaptation.minimumNits > 0.0f
                ? resolvedDisplay_.adaptation.minimumNits
                : displayCapabilities_ ? displayCapabilities_->minLuminanceNits : 0.0f,
            // M9c C6: keyed by the application frame (deterministic, never wall time).
            .ditherStrength = config_.outputDither.effectiveStrength(),
            .calibrationPattern = calibrationPattern_,   // M9d D2c
            .ditherFrame = static_cast<uint32_t>(applicationFrameIndex),
            // A benchmark's cut schedule, plus one revision per scene opened.
            .viewHistoryResetRevision = frameRequests_.viewHistoryResetRevision.value_or(0u) +
                assets_.sceneOpenRevision() + viewSourceRevision_,
            .temporalJitter = config_.temporalJitter.value_or(
                config_.antiAliasing == AntiAliasingMode::Taa),
            .temporalJitterSequenceLength = config_.temporalJitterSequenceLength,
            // M9.5: auto-exposure adapts over view time; deterministic content
            // (benchmarks, captures) advances a simulated 60 Hz clock instead
            // of wall time, so captures are reproducible.
            .timeSeconds = policy_.deterministicContent
                ? static_cast<double>(applicationFrameIndex) / 60.0 : glfwGetTime(),
            .postOverrides = postResolver_.resolve(sceneWorld_, renderCamera.position,
                viewCamera),
            .physicalExposure = physicalExposureOf(viewCamera.isNull()
                ? frameRequests_.freeCameraLens.value_or(view.editorCameraLens)
                : registry.getComponent<CameraComponent>(viewCamera)),
            .physicalMotionBlur = physicalMotionBlurOf(viewCamera.isNull()
                ? frameRequests_.freeCameraLens.value_or(view.editorCameraLens)
                : registry.getComponent<CameraComponent>(viewCamera)),
            .physicalDepthOfField = physicalDepthOfFieldOf(viewCamera.isNull()
                ? frameRequests_.freeCameraLens.value_or(view.editorCameraLens)
                : registry.getComponent<CameraComponent>(viewCamera)),
            .physicalLens = physicalLensOf(viewCamera.isNull()   // M9c C9
                ? frameRequests_.freeCameraLens.value_or(view.editorCameraLens)
                : registry.getComponent<CameraComponent>(viewCamera)),
        });
        if (!frameRequests_.suppressGridOverlay && !view.assetPreviewActive) {
            extractor_.setGridOverlay(editorHost_.viewportGridOverlay(
                extractor_.viewMatrix(), extractor_.projectionMatrix()));
        }

        // --- 3-5. EXTRACTION, SORTING AND SCHEDULES ---
        const RenderFrame& renderFrame = extractor_.extract({
            .forceWireframe = config_.forceWireframe,
            .changedTransforms = changedTransformsThisFrame_,
            .environmentCookKey = &assets_.activeEnvironmentCookKey(),
            .applicationFrameIndex = applicationFrameIndex,
            .stageObserver = this,
        });
        stageFrame_ = &frame;
        frame.renderFrame = &renderFrame;


        // M9c C5b: this frame's resolved volume / camera grade, published at the frame
        // boundary (with the LUT) so its upload completes before a frame reads it.
        resolvedVolumeGrade_ = renderFrame.post.volumeGrade();

        // Shadows, probe captures, G-buffer, lighting, forward and
        // transparency, output and UI. The observer's scene-linear and
        // output submit points are reported from the stage boundaries.
        renderBackend->submitFrame(renderFrame);
        frame.renderFrame = nullptr;
        stageFrame_ = nullptr;
        extractor_.releaseFrame();

        if (renderBackend->endFrame() == FrameStatus::RecreateSwapchain) {
            framebufferResized = false;
            recreateSwapchain();
            return;
        }
        if (dualViews) editorHost_.viewRendered(renderView);
        if (!screenshots_.idle())
            if (const auto result = screenshots_.poll(*renderBackend))
                reportScreenshot(*result);
        if (observer_) {
            const uint64_t switchesBefore = outputTransportSwitchCount_;
            frame.outputTransportPending = pendingOutputTransport_.has_value();
            observer_->onFrameEnd(frame);
            if (outputTransportSwitchCount_ != switchesBefore) return;
        }
        flushProjectSettings(false);
        // M9c C3: a changed LUT mode or peak starts a bake; a finished bake is
        // published here, between frames.
        refreshDisplayCapabilitiesIfDue();
        refreshColorLuts();   // M9c C5c
        requestOutputLut();
        publishOutputLut();
        updateVolumeGradeFolding();   // M9c C5e (and the per-pixel grade)
        if (pendingOutputTransport_) {
            const Color::OutputTransport requested = *pendingOutputTransport_;
            pendingOutputTransport_.reset();
            (void)switchOutputTransport(requested);
            return;
        }
        if (pendingAntiAliasing_) {
            switchAntiAliasing(*pendingAntiAliasing_);
            pendingAntiAliasing_.reset();
            return;
        }
        if (pendingBloom_) {
            const BloomSettings requested = *pendingBloom_;
            pendingBloom_.reset();
            if (switchBloom(requested)) return;
        }
        if (pendingMotionBlur_) {   // M9c C7
            const MotionBlurSettings requested = *pendingMotionBlur_;
            pendingMotionBlur_.reset();
            if (switchMotionBlur(requested)) return;
        }
        if (pendingDepthOfField_) {   // M9c C8
            const DepthOfFieldSettings requested = *pendingDepthOfField_;
            pendingDepthOfField_.reset();
            if (switchDepthOfField(requested)) return;
        }
        if (pendingLensEffects_) {   // M9c C9
            const LensEffectsSettings requested = *pendingLensEffects_;
            pendingLensEffects_.reset();
            if (switchLensEffects(requested)) return;
        }
        if (pendingTextureAnisotropy_) {
            const uint32_t requested = *pendingTextureAnisotropy_;
            pendingTextureAnisotropy_.reset();
            switchTextureAnisotropy(requested);
        }
        if (pendingExposure_) {
            const PendingExposure requested = *pendingExposure_;
            pendingExposure_.reset();
            if (switchExposure(requested.mode, requested.settings)) return;
        }
        if (!policy_.fullscreenScenePresentation && config_.windowVisible) {
            const RenderExtent requested =
                editorRequests.requestedSceneExtent;
            if (requested.width == 0 || requested.height == 0 ||
                (requested.width == renderExtent_.width &&
                    requested.height == renderExtent_.height)) {
                // The steady/minimized path performs no clock query, target
                // allocation, descriptor update, or graph rebuild.
                viewportExtentPolicy_.reset();
                return;
            }
            const uint64_t nowMilliseconds = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            if (const auto replacement = viewportExtentPolicy_.observe(
                    requested, renderExtent_, nowMilliseconds)) {
                cpuProfiler_.recordCounter("viewport.resize.requests", 1);
                std::string diagnostic;
                const auto resizeStart = std::chrono::steady_clock::now();
                const bool resized = renderBackend->resizeSceneRenderExtent(
                    *replacement, diagnostic);
                const uint64_t resizeNanoseconds = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - resizeStart).count());
                cpuProfiler_.recordCounter(
                    "viewport.resize.cpu_ns", resizeNanoseconds);
                if (resized) {
                    renderExtent_ = renderBackend->getRenderExtent();
                    viewportExtentDiagnostic_.clear();
                    cpuProfiler_.recordCounter("viewport.resize.successes", 1);
                    cpuProfiler_.recordCounter("viewport.target.pixels",
                        static_cast<uint64_t>(renderExtent_.width) *
                            renderExtent_.height);
                    engineLog_.info("renderer.viewport",
                        "Scene target resized to " +
                            std::to_string(renderExtent_.width) + "x" +
                            std::to_string(renderExtent_.height));
                }
                else {
                    viewportExtentPolicy_.reportFailure(nowMilliseconds);
                    viewportExtentDiagnostic_ = diagnostic.empty()
                        ? "Scene target resize failed; retaining the previous target"
                        : std::move(diagnostic);
                    cpuProfiler_.recordCounter("viewport.resize.failures", 1);
                    engineLog_.warning(
                        "renderer.viewport", viewportExtentDiagnostic_);
                }
            }
        }
    }

    // --- GLFW CALLBACK STUBS ---
    void FrameOrchestrator::framebufferResizeCallback(GLFWwindow* window, int width, int height) {
        auto app = reinterpret_cast<FrameOrchestrator*>(glfwGetWindowUserPointer(window));
        if (app) app->framebufferResized = true;
    }

    void FrameOrchestrator::mouse_callback(GLFWwindow* window, double xposIn, double yposIn) {
        auto app = reinterpret_cast<FrameOrchestrator*>(glfwGetWindowUserPointer(window));
        if (!app) return;

        float xpos = static_cast<float>(xposIn);
        float ypos = static_cast<float>(yposIn);

        if (app->firstMouse) {
            app->lastX = xpos;
            app->lastY = ypos;
            app->firstMouse = false;
        }

        float xoffset = xpos - app->lastX;
        float yoffset = app->lastY - ypos;
        app->lastX = xpos;
        app->lastY = ypos;

        // Asset documents own their orbit controls through ImGui and never move
        // the active scene camera while being inspected.
        if (!app->editorHost_.assetViewerFocused() &&
            (app->editorHost_.sceneViewportHovered() || glfwGetInputMode(window, GLFW_CURSOR) == GLFW_CURSOR_DISABLED) &&
            glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS) {
            xoffset *= app->mouseSensitivity;
            yoffset *= app->mouseSensitivity;

            // INVERSION FIX: Swap += to -= if your X or Y still feels backward!
            app->yaw += xoffset;
            app->pitch += yoffset;

            // Clamp pitch to prevent flipping upside down
            if (app->pitch > 89.0f)  app->pitch = 89.0f;
            if (app->pitch < -89.0f) app->pitch = -89.0f;

            glm::vec3 front;
            front.x = cos(glm::radians(app->yaw)) * cos(glm::radians(app->pitch));
            front.y = sin(glm::radians(app->pitch));
            front.z = sin(glm::radians(app->yaw)) * cos(glm::radians(app->pitch));
            app->camera_.front = glm::normalize(front);
        }
    }

    void FrameOrchestrator::scroll_callback(GLFWwindow* window, double xoffset, double yoffset) {
        auto app = reinterpret_cast<FrameOrchestrator*>(glfwGetWindowUserPointer(window));
        if (!app) return;
        if (app->editorHost_.assetViewerFocused() || !app->editorHost_.sceneViewportHovered()) return;

        // Use scroll wheel to change camera fly speed
        app->cameraSpeed += static_cast<float>(yoffset) * 0.5f;
        if (app->cameraSpeed < 0.1f) app->cameraSpeed = 0.1f;
        if (app->cameraSpeed > 20.0f) app->cameraSpeed = 20.0f;
    }

    void FrameOrchestrator::mouse_button_callback(GLFWwindow* window, int button, int action, int mods) {
        auto app = reinterpret_cast<FrameOrchestrator*>(glfwGetWindowUserPointer(window));
        if (!app) return;

        // Only activate camera look on Right Click
        if (button == GLFW_MOUSE_BUTTON_RIGHT &&
            ((!app->editorHost_.assetViewerFocused() && app->editorHost_.sceneViewportHovered()) || action == GLFW_RELEASE)) {
            if (action == GLFW_PRESS) {
                app->firstMouse = true; // Prevent violent camera snapping
                glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_DISABLED); // Hide cursor
            }
            else if (action == GLFW_RELEASE) {
                glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL); // Show cursor
            }
        }
    }
    void FrameOrchestrator::processInput(GLFWwindow* window) {
        CpuScope inputScope(cpuProfiler_, "cpu.input");
        if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS)
            glfwSetWindowShouldClose(window, true);

        // Only move camera if Right Mouse Button is held down (standard editor behavior)
        if (editorHost_.assetViewerFocused() && glfwGetInputMode(window, GLFW_CURSOR) == GLFW_CURSOR_DISABLED)
            glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
        if (!editorHost_.assetViewerFocused() && glfwGetInputMode(window, GLFW_CURSOR) == GLFW_CURSOR_DISABLED &&
            glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS) {
            float velocity = cameraSpeed * deltaTime;
            if (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS)
                camera_.position += camera_.front * velocity;
            if (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS)
                camera_.position -= camera_.front * velocity;
            if (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS)
                camera_.position -= glm::normalize(glm::cross(camera_.front, camera_.up)) * velocity;
            if (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS)
                camera_.position += glm::normalize(glm::cross(camera_.front, camera_.up)) * velocity;
        }
    }

    void FrameOrchestrator::recreateSwapchain() {
        if (renderBackend) {
            renderBackend->recreateSwapchain(window);
            renderExtent_ = renderBackend->getRenderExtent();
            renderRuntimeInfo_ = renderBackend->getRuntimeInfo();
            refreshDisplayCapabilities();   // the window may be on another monitor
            if (renderRuntimeInfo_.effectiveOutputTransportMode !=
                    outputTransformLutTransport_) {
                replaceOutputTransformLut(
                    renderRuntimeInfo_.effectiveOutputTransportMode);
            }
            publishOutputTransportStatus();
        }
    }

    float FrameOrchestrator::effectivePeakNits() const {
        return resolvedDisplay_.peakNits;
    }

    float FrameOrchestrator::basePeakNits(DisplayValueSource& source) const {
        // M9c C3: the chosen report when plausible (some monitors report 0 or
        // 10,000), otherwise the setting.
        const auto plausible = [](float nits) { return nits >= 100.0f && nits <= 10000.0f; };
        if (displayCapabilities_) {
            if (config_.peakSource == DisplayPeakSource::WindowsProfile &&
                plausible(displayCapabilities_->maxLuminanceNits)) {
                source = DisplayValueSource::Windows;
                return displayCapabilities_->maxLuminanceNits;
            }
            if (config_.peakSource == DisplayPeakSource::MonitorEdid &&
                displayCapabilities_->edidHdrMetadata &&
                plausible(displayCapabilities_->edidMaxLuminanceNits)) {
                source = DisplayValueSource::Edid;
                return displayCapabilities_->edidMaxLuminanceNits;
            }
        }
        source = DisplayValueSource::Project;
        return static_cast<float>(config_.peakNits);
    }

    void FrameOrchestrator::resolveDisplaySettings() {
        DisplayInputs inputs;
        inputs.peakNits = basePeakNits(inputs.peakSource);
        inputs.referenceWhiteNits = config_.neutral.referenceWhiteNits;
        inputs.adaptation = config_.displayAdaptation;
        inputs.fullFrameNits = config_.displayFullFrameNits;
        inputs.commandLine = config_.displayCommandLine;
        // --peak-nits is the peak only while the peak comes from the setting.
        inputs.commandLine.peak = inputs.commandLine.peak &&
            config_.peakSource == DisplayPeakSource::Setting;
        SelectedDisplayProfile selected{};
        if (displayCapabilities_) {
            selected = selectDisplayProfile(config_.displayCalibration,
                displayCapabilities_->displayId, displayCapabilities_->maxLuminanceNits,
                config_.displayProfile);
        }
        // The calibration screen's draft previews in place of the chosen profile.
        resolvedDisplay_ = resolveDisplay(inputs,
            displayPreviewProfile_ ? &*displayPreviewProfile_ : selected.profile);
        activeDisplayProfile_ = selected.profile ? selected.profile->name : std::string();
        activeDisplayProfileChoice_ = selected.choice;
        publishDisplayCalibrationStatus();
    }

    void FrameOrchestrator::publishDisplayCalibrationStatus() {
        DisplayCalibrationStatus status;
        status.calibration = config_.displayCalibration;
        if (displayCapabilities_) {
            status.displayId = displayCapabilities_->displayId;
            status.displayName = displayCapabilities_->monitorName;
            status.reportedPeakNits = displayCapabilities_->maxLuminanceNits;
            status.reportedFullFrameNits = displayCapabilities_->maxFullFrameLuminanceNits;
        }
        status.projectReferenceWhiteNits = config_.neutral.referenceWhiteNits;
        status.activeProfile = activeDisplayProfile_;
        status.activeChoice = activeDisplayProfileChoice_;
        status.resolved = resolvedDisplay_;
        status.writable = !config_.displayCalibrationPath.empty();
        status.hdrOutput = renderRuntimeInfo_.effectiveOutputTransportMode !=
            Color::OutputTransport::SdrSrgb;
        editorHost_.setDisplayCalibrationStatus(std::move(status));
    }

    void FrameOrchestrator::refreshDisplayCapabilities() {
        lastDisplayQuery_ = std::chrono::steady_clock::now();
        displayCapabilities_ = Platform::queryDisplayCapabilities(window);
        resolveDisplaySettings();
        char text[640];
        if (displayCapabilities_) {
            const auto& d = *displayCapabilities_;
            char edid[96] = "no EDID HDR metadata";
            if (d.edidHdrMetadata)
                std::snprintf(edid, sizeof(edid), "EDID %.0f nits, frame avg %.0f, min %.5f",
                    d.edidMaxLuminanceNits, d.edidMaxFrameAverageNits, d.edidMinLuminanceNits);
            // M9d D2b: the active calibration profile is always stated, because the
            // monitor's HDR mode cannot be detected.
            char profile[160] = "no calibration profile";
            if (!activeDisplayProfile_.empty()) {
                const char* how =
                    activeDisplayProfileChoice_ == DisplayProfileChoice::Automatic
                        ? "chosen automatically"
                    : activeDisplayProfileChoice_ == DisplayProfileChoice::CommandLine
                        ? "from the command line" : "selected";
                std::snprintf(profile, sizeof(profile), "calibration profile \"%s\" (%s)",
                    activeDisplayProfile_.c_str(), how);
            }
            std::snprintf(text, sizeof(text),
                "Display: %s (%s) on %s, HDR %s, %u bits. Windows %.0f nits, full frame %.0f, "
                "min %.4f; %s; %s",
                d.monitorName.empty() ? "monitor" : d.monitorName.c_str(),
                d.displayId.c_str(),
                d.deviceName.c_str(), d.hdrColorSpaceActive ? "on" : "off", d.bitsPerColor,
                d.maxLuminanceNits, d.maxFullFrameLuminanceNits, d.minLuminanceNits, edid,
                profile);
        }
        else {
            std::snprintf(text, sizeof(text),
                "Display: capabilities unavailable (peak from the setting)");
        }
        // Reported only when it changes (the editor re-queries periodically).
        if (displayStatus_ != text) {
            displayStatus_ = text;
            std::printf("%s\n", text);
            editorHost_.setOutputLutStatus(displayStatus_, outputLutStatus_,
                displayCapabilities_ ? displayCapabilities_->maxLuminanceNits : 0.0f,
                displayCapabilities_ && displayCapabilities_->edidHdrMetadata
                    ? displayCapabilities_->edidMaxLuminanceNits : 0.0f);
        }
    }

    void FrameOrchestrator::refreshDisplayCapabilitiesIfDue() {
        // M9c C3: a monitor HDR-mode change (True Black 400 / Peak 1000) changes the
        // reported peak without recreating the swapchain. Interactive runs using the
        // display's peak re-query every two seconds; measurement runs never do.
        // M9d D2b: a calibrated display is watched too, since the reported peak picks
        // the profile.
        if (policy_.deterministicContent ||
            (config_.peakSource == DisplayPeakSource::Setting &&
                config_.displayCalibration.displays.empty()))
            return;
        if (std::chrono::steady_clock::now() - lastDisplayQuery_ >= std::chrono::seconds(2))
            refreshDisplayCapabilities();
    }

    void FrameOrchestrator::replaceOutputTransformLut(
        Color::OutputTransport effectiveTransport) {
        if (!renderBackend) return;
        if (effectiveTransport == Color::OutputTransport::Automatic) {
            throw std::logic_error(
                "The backend returned an unresolved automatic output transport.");
        }
        outputTransformLutTransport_ = effectiveTransport;
        requestOutputLut();
        // A LUT of the right class is needed before the next frame: an SDR table
        // encodes sRGB codes and an HDR one PQ, so a frame must never pair one with
        // the other transport. Wait for the bake here (startup or a transport-class
        // change, both already a swapchain rebuild; never a steady frame). A peak
        // change within a class keeps the old table until the new one is ready.
        const bool hdr = effectiveTransport != Color::OutputTransport::SdrSrgb;
        const auto& published = outputLuts_->published();
        if (!outputTransformLut.isValid() || !published || published->hdr != hdr)
            outputLuts_->waitForPending();
        publishOutputLut();
    }

    void FrameOrchestrator::requestOutputLut() {
        outputLuts_->request(baseOutputLutRequest());
    }

    OutputLutRequest FrameOrchestrator::baseOutputLutRequest() const {
        // scRGB and HDR10 share one PQ Rec.2100 LUT; only their post-LUT
        // encoding/composition differs.
        // M9c C4: ACES 2 and Iridium Neutral bake the table; the shader-only
        // operators (legacy fitted, identity) keep an ACES 2 table bound, unused.
        return OutputLutRequest{
            .mode = config_.outputLutMode,
            .hdr = outputTransformLutTransport_ != Color::OutputTransport::SdrSrgb,
            .peakNits = effectivePeakNits(),
            .limitingPrimaries = Color::Aces2Gamut::P3D65,
            .academyExactGamutEdge = config_.aces2AcademyExactGamutEdge,
            .outputOperator = Color::bakesToOutputLut(config_.outputOperator)
                ? config_.outputOperator : Color::OutputOperator::Aces2,
            // M9d D2b: the resolved display (command line, calibration profile, then
            // the project): the reference white capped at the full-frame level.
            .referenceWhiteNits = resolvedDisplay_.effectiveReferenceWhiteNits(),
            .gamutCompressionStart = config_.neutral.gamutCompressionStart,
            .gamutCompressionFocus = config_.neutral.gamutCompressionFocus,
            .adaptation = resolvedDisplay_.adaptation,
            .grade = config_.grade,
            .gradeLut = config_.grade.lut == projectLutGuid_ ? projectLut_ : nullptr,
        };
    }

    void FrameOrchestrator::unfoldVolumeGrade(bool rebindBase) {
        if (!volumeGradeFolded_) return;
        volumeGradeFolded_ = false;
        if (rebindBase && outputTransformLut.isValid())
            renderBackend->setOutputTransformLut(outputTransformLut, baseLutShape_);
        // No drain: frames in flight keep the folded table until the deletion queue.
        if (foldedTable_.isValid()) renderBackend->freeTexture(foldedTable_);
        foldedTable_ = {};
        foldedLut_.reset();
        // The per-pixel grade resumes at this same boundary.
        updateVolumeGrade(resolvedVolumeGrade_, volumeLut_);
    }

    void FrameOrchestrator::updateVolumeGradeFolding() {
        if (!renderBackend) return;
        const Color::ColorGrade& grade = resolvedVolumeGrade_;
        const std::shared_ptr<const Color::ColorLut> lut = grade.lut.isNil() ? nullptr : volumeLut_;
        if (grade == settleGrade_ && lut == settleLut_) {
            if (settledFrames_ < VolumeGradeSettleFrames) ++settledFrames_;
        }
        else {
            settleGrade_ = grade;
            settleLut_ = lut;
            settledFrames_ = 0;
        }
        if (volumeGradeFolded_ && !(grade == foldedGrade_ && lut == foldedLut_))
            unfoldVolumeGrade(true);
        // Foldable: a grade whose LUT (if any) has loaded, over a published table.
        const bool foldable = config_.volumeGradeFold && !grade.isIdentity() &&
            (grade.lut.isNil() || lut) && outputTransformLut.isValid();
        if (!volumeGradeFolded_ && foldable && settledFrames_ >= VolumeGradeSettleFrames) {
            OutputLutRequest folded = baseOutputLutRequest();
            folded.volumeGrade = grade;
            folded.volumeGradeLut = lut;
            foldedLuts_->request(folded);   // an equal pending request does nothing
        }
        if (std::optional<Color::AcesOutputLut> table = foldedLuts_->takeReady()) {
            const auto& baked = foldedLuts_->published();
            OutputLutRequest base = baked ? *baked : OutputLutRequest{};
            base.volumeGrade = {};
            base.volumeGradeLut.reset();
            // Fold only a table of this grade over the current base (else: stale).
            if (!volumeGradeFolded_ && foldable && baked && baked->volumeGrade == grade &&
                baked->volumeGradeLut == lut && base == baseOutputLutRequest()) {
                const TextureHandle replacement = renderBackend->allocateTexture(TextureDesc{
                    .width = table->width(), .height = table->height(),
                    .format = table->halfPrecision() ? TextureFormat::RGBA16_SFloat
                        : TextureFormat::RGBA32_SFloat,
                    .usageClass = TextureUsageClass::Sampled2D,
                    .sampler = { .minFilter = FilterMode::Nearest,
                        .magFilter = FilterMode::Nearest,
                        .addressU = SamplerAddressMode::ClampToEdge,
                        .addressV = SamplerAddressMode::ClampToEdge } },
                    table->halfPrecision() ? std::as_bytes(std::span(table->rgba16f))
                        : std::as_bytes(std::span(table->rgba32f)));
                renderBackend->setOutputTransformLut(replacement,
                    { .size = table->size, .logRange = table->logRange() });
                foldedTable_ = replacement;
                volumeGradeFolded_ = true;
                foldedGrade_ = grade;
                foldedLut_ = lut;
                // The table now holds the grade: the per-pixel grade turns off.
                updateVolumeGrade(Color::ColorGrade{}, nullptr);
                std::printf("Volume grade folded into the output table (baked in %.1f ms)\n",
                    foldedLuts_->lastBakeMilliseconds());
            }
        }
        if (!volumeGradeFolded_) updateVolumeGrade(grade, lut);
    }

    void FrameOrchestrator::publishOutputLut() {
        std::optional<Color::AcesOutputLut> outputLut = outputLuts_->takeReady();
        if (!outputLut) return;
        if (outputLut->minimumLog2 != -10.0f)
            throw std::runtime_error("output LUT shaper must start at 2^-10");
        // The 2D tile atlas, uploaded as stored (AcesOutputLut::texelIndex).
        const TextureDesc outputLutDesc{
            .width = outputLut->width(),
            .height = outputLut->height(),
            .format = outputLut->halfPrecision() ? TextureFormat::RGBA16_SFloat
                : TextureFormat::RGBA32_SFloat,
            .usageClass = TextureUsageClass::Sampled2D,
            .sampler = {
                .minFilter = FilterMode::Nearest,
                .magFilter = FilterMode::Nearest,
                .addressU = SamplerAddressMode::ClampToEdge,
                .addressV = SamplerAddressMode::ClampToEdge,
            },
        };
        const TextureHandle replacement = renderBackend->allocateTexture(outputLutDesc,
            outputLut->halfPrecision() ? std::as_bytes(std::span(outputLut->rgba16f))
                : std::as_bytes(std::span(outputLut->rgba32f)));
        // No frame drain (M9c C3): frames in flight keep the old LUT, which the
        // deletion queue destroys after its last frame.
        // M9c C5e: a new base table makes a folded table stale: unfold (the per-pixel
        // grade resumes now) and fold again once the new base's folded bake is ready.
        unfoldVolumeGrade(false);
        baseLutShape_ = { .size = outputLut->size, .logRange = outputLut->logRange() };
        renderBackend->setOutputTransformLut(replacement, baseLutShape_);
        if (outputTransformLut.isValid()) renderBackend->freeTexture(outputTransformLut);
        outputTransformLut = replacement;
        if (const auto& published = outputLuts_->published()) {
            char text[224];
            const auto operatorLabel = [](Color::OutputOperator op) {
                switch (op) {
                case Color::OutputOperator::IridiumNeutral: return "Iridium Neutral";
                case Color::OutputOperator::AgX: return "AgX";
                case Color::OutputOperator::KhronosPbrNeutral: return "Khronos PBR Neutral";
                default: return "engine ACES 2";
                }
            };
            if (published->generates())
                std::snprintf(text, sizeof(text),
                    "Output LUT: %s %s, peak %.0f nits, %u^3 %s, shaper top 2^%.2f, baked in %.1f ms",
                    operatorLabel(published->outputOperator),
                    published->hdr ? "HDR (P3-D65 limited, Rec.2100 PQ)" : "SDR (Rec.709, 100 nits)",
                    published->hdr ? published->peakNits : 100.0f, outputLut->size,
                    outputLut->halfPrecision() ? "RGBA16F" : "RGBA32F", outputLut->maximumLog2,
                    outputLuts_->lastBakeMilliseconds());
            else
                std::snprintf(text, sizeof(text), "Output LUT: pinned Academy ACES 2 %s",
                    published->hdr ? "P3-D65 1000-nit PQ" : "Rec.709 100-nit sRGB");
            outputLutStatus_ = text;
            std::printf("%s\n", text);
            editorHost_.setOutputLutStatus(displayStatus_, outputLutStatus_,
                displayCapabilities_ ? displayCapabilities_->maxLuminanceNits : 0.0f,
                displayCapabilities_ && displayCapabilities_->edidHdrMetadata
                    ? displayCapabilities_->edidMaxLuminanceNits : 0.0f);
        }
    }

    void FrameOrchestrator::publishOutputTransportStatus() {
        editorHost_.setOutputTransportStatus(
            renderRuntimeInfo_.requestedOutputTransportMode,
            renderRuntimeInfo_.effectiveOutputTransportMode,
            renderRuntimeInfo_.supportedOutputTransportModes,
            renderRuntimeInfo_.outputTransportDiagnostic);
    }

    OutputTransportSwitchResult FrameOrchestrator::switchOutputTransport(
        Color::OutputTransport requested) {
        const auto switchStart = std::chrono::steady_clock::now();
        renderBackend->setOutputTransport(window, requested);
        renderRuntimeInfo_ = renderBackend->getRuntimeInfo();
        replaceOutputTransformLut(
            renderRuntimeInfo_.effectiveOutputTransportMode);
        publishOutputTransportStatus();
        const uint64_t switchNanoseconds = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - switchStart).count());
        ++outputTransportSwitchCount_;
        std::cout << "IRIDIUM_OUTPUT_TRANSPORT_SWITCH {\"requested\":\""
            << renderRuntimeInfo_.requestedOutputTransport
            << "\",\"effective\":\""
            << renderRuntimeInfo_.effectiveOutputTransport
            << "\",\"diagnostic\":\""
            << renderRuntimeInfo_.outputTransportDiagnostic
            << "\",\"duration_ns\":" << switchNanoseconds
            << "}\n" << std::flush;
        return OutputTransportSwitchResult{
            .requested = renderRuntimeInfo_.requestedOutputTransport,
            .effective = renderRuntimeInfo_.effectiveOutputTransport,
            .diagnostic = renderRuntimeInfo_.outputTransportDiagnostic,
            .durationNanoseconds = switchNanoseconds,
        };
    }

    void FrameOrchestrator::switchAntiAliasing(AntiAliasingMode requested) {
        // Jitter follows the mode unless --temporal-jitter pinned it.
        std::string diagnostic;
        if (renderBackend->setAntiAliasing(requested, diagnostic))
            config_.antiAliasing = requested;
        else
            std::cerr << "Anti-aliasing switch failed: " << diagnostic << '\n';
        editorHost_.setAntiAliasingStatus(config_.antiAliasing, std::move(diagnostic));
    }

    bool FrameOrchestrator::switchBloom(const BloomSettings& requested) {
        const bool topology = requested.enabled != config_.bloom.enabled ||
            (requested.enabled && requested.levels != config_.bloom.levels);
        std::string diagnostic;
        if (renderBackend->setBloom(requested, diagnostic))
            config_.bloom = requested;
        else
            std::cerr << "Bloom switch failed: " << diagnostic << '\n';
        editorHost_.setBloomStatus(config_.bloom, std::move(diagnostic));
        return topology;
    }

    bool FrameOrchestrator::switchMotionBlur(const MotionBlurSettings& requested) {
        const bool topology = requested.enabled != config_.motionBlur.enabled ||
            (requested.enabled && requested.maxRadiusPixels != config_.motionBlur.maxRadiusPixels);
        std::string diagnostic;
        if (renderBackend->setMotionBlur(requested, diagnostic))
            config_.motionBlur = requested;
        else
            std::cerr << "Motion blur switch failed: " << diagnostic << '\n';
        editorHost_.setMotionBlurStatus(config_.motionBlur, std::move(diagnostic));
        return topology;
    }

    bool FrameOrchestrator::switchLensEffects(const LensEffectsSettings& requested) {
        // C9b: turning the flare on or off changes the graph.
        const bool topology = requested.flare != config_.lensEffects.flare;
        std::string diagnostic;
        if (renderBackend->setLensEffects(requested, diagnostic))
            config_.lensEffects = requested;
        else
            std::cerr << "Lens effects switch failed: " << diagnostic << '\n';
        editorHost_.setLensEffectsStatus(config_.lensEffects, std::move(diagnostic));
        return topology;
    }

    bool FrameOrchestrator::switchDepthOfField(const DepthOfFieldSettings& requested) {
        const bool topology = requested.enabled != config_.depthOfField.enabled ||
            (requested.enabled &&
                (requested.maxRadiusPixels != config_.depthOfField.maxRadiusPixels ||
                    requested.beforeTemporalAa != config_.depthOfField.beforeTemporalAa));
        std::string diagnostic;
        if (renderBackend->setDepthOfField(requested, diagnostic))
            config_.depthOfField = requested;
        else
            std::cerr << "Depth of field switch failed: " << diagnostic << '\n';
        editorHost_.setDepthOfFieldStatus(config_.depthOfField, std::move(diagnostic));
        return topology;
    }

    void FrameOrchestrator::switchTextureAnisotropy(uint32_t requested) {
        std::string diagnostic;
        if (renderBackend->setTextureAnisotropy(requested, diagnostic))
            config_.textureAnisotropy = requested;
        else
            std::cerr << "Texture anisotropy switch failed: " << diagnostic << '\n';
        renderRuntimeInfo_ = renderBackend->getRuntimeInfo();
        editorHost_.setTextureAnisotropyStatus(config_.textureAnisotropy,
            renderRuntimeInfo_.textureAnisotropy, std::move(diagnostic));
    }

    bool FrameOrchestrator::switchExposure(ExposureMode mode,
        const AutoExposureSettings& settings) {
        const bool topology = mode != config_.exposureMode;
        std::string diagnostic;
        if (renderBackend->setExposure(mode, settings, diagnostic)) {
            config_.exposureMode = mode;
            config_.autoExposureSettings = settings;
        }
        else
            std::cerr << "Exposure switch failed: " << diagnostic << '\n';
        editorHost_.setExposureStatus(config_.exposureMode,
            config_.autoExposureSettings.value_or(AutoExposureSettings{}), std::move(diagnostic));
        return topology;
    }

    bool FrameOrchestrator::resizeSceneExtent(RenderExtent requested,
        std::string& diagnostic) {
        const bool resized = renderBackend->resizeSceneRenderExtent(
            requested, diagnostic);
        if (resized) renderExtent_ = renderBackend->getRenderExtent();
        return resized;
    }

} // namespace Iridium
