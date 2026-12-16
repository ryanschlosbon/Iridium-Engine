#include "qualification/harness/QualificationHarness.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

#include "assets/AssetManager.h"
#include "core/ProjectAssetRoots.h"
#include "platform/SystemProfile.h"
#include "profiling/CpuProfiler.h"
#include "qualification/harness/HarnessDetail.h"
#include "qualification/harness/StarvationLoad.h"
#include "qualification/vulkan/VulkanQualificationExtension.h"
#include "renderer/rhi/Mesh.h"
#include "renderer/rhi/RenderFrame.h"
#include "renderer/rhi/TransparencyQualityOverride.h"
#include "renderer/rhi/ViewMotion.h"

namespace Iridium {

    AppRunPolicy qualificationRunPolicy(const QualificationOptions& options) {
        const bool benchmark = !options.benchmarkId.empty();
        return AppRunPolicy{
            .deterministicContent = benchmark,
            .fullscreenScenePresentation = benchmark,
            .colorValidationOverlay = benchmark &&
                options.benchmarkId == "color_volume_transparency_v1",
            .ownsStartupContent = benchmark,
            .routing = {
                .forceDirectGBufferReference =
                    options.forceDirectGBufferReference,
                .forceDirectShadowReference = options.forceDirectShadowReference,
                .forceDirectProbeCaptureReference =
                    options.forceDirectProbeCaptureReference,
                .weightedOitOrderSeed = options.weightedOitOrderSeed,
                .gpuLodMinimumResidentLevel = options.gpuLodMinimumResidentLevel,
                .verifyGpuSceneObservations = options.extractionVerifier,
                .progressiveTexturePublication = options.progressivePublication,
                .textureStreamBudgetBytes = options.textureStreamBudgetMib << 20,
                .textureStreamBudgetMilliseconds =
                    static_cast<double>(options.textureStreamBudgetMicroseconds) /
                    1000.0,
            },
        };
    }

    QualificationBackendConfig qualificationBackendConfig(
        const QualificationOptions& options) {
        return QualificationBackendConfig{
            .shadowIndirectOracle = options.shadowIndirectQualificationOracle,
            .gpuLodOracle = options.gpuLodQualificationOracle,
            .probeLodOracle = options.probeLodQualificationOracle,
            .depthOcclusionOracle = options.depthOcclusionQualificationOracle,
            .virtualShadowDepthOracle =
                options.virtualShadowDepthQualificationOracle,
            .indirectStreamDigest = options.indirectStreamDigest,
            .casterRevisionOracle = options.casterRevisionOracle,
            .aliasPoison = options.aliasPoison,
            .validateProbeCaptureTargets = options.validateReflectionProbes,
            .exposureTrace = options.exposureTrace,
            .simulateDeviceLostReportFrame = options.simulateDeviceLostReportFrame,
        };
    }

    std::unique_ptr<IFrameObserver> createQualificationHarness(
        const QualificationOptions& options) {
        return std::make_unique<QualificationHarness>(options,
            std::make_unique<VulkanQualificationExtension>());
    }

    QualificationHarness::QualificationHarness(QualificationOptions options,
        std::unique_ptr<IQualificationBackend> backend)
        : options_(std::move(options)),
          policy_(qualificationRunPolicy(options_)),
          backend_(std::move(backend)) {
        if (!backend_)
            throw std::invalid_argument(
                "The qualification harness requires a backend extension");
        extensions_[0] = &backend_->backendExtension();
    }

    void QualificationHarness::onStartup(StartupPhase phase,
        AppStartupContext& context) {
        switch (phase) {
        case StartupPhase::Configure:
            // Oracles and graph hooks are fixed before the backend exists.
            backend_->configureQualification(
                qualificationBackendConfig(options_));
            loadScriptedChanges(context);
            return;
        case StartupPhase::BackendReady:
            capabilities_ = context.capabilities;
            assets_ = context.assets;
            std::cout << "IRIDIUM_TRANSPARENCY_EXECUTION {\"mode\":\""
                << transparencyExecutionModeName(
                    context.transparencyExecutionMode)
                << "\",\"developer_override\":false}\n";
            allocateTableScaleProbes(context);
            return;
        case StartupPhase::ContentLoad:
            loadBenchmarkContent(context);
            return;
        case StartupPhase::ScenePrerequisites:
            checkPreconditions(context);
            return;
        case StartupPhase::TopologyReady:
            prepareBenchmarkModelTopology(context);
            recordTopologyBaselines(context);
            return;
        case StartupPhase::SceneConstruction:
            if (benchmark_) constructBenchmarkScene(context);
            constructGeneratedLights(context);
            return;
        case StartupPhase::SceneComplete:
            constructProbeValidationEntities(context);
            constructVolumeGradeEntity(context);
            return;
        case StartupPhase::Ready:
            allocateResidencyChurnProbe(context);
            prepareScriptedChanges(context);
            startStarvationLoad(context);
            if (options_.allocationTrace) {
                // The measured frames from frame-limit / 2 on.
                allocationTrace_ = std::make_unique<AllocationTrace>(
                    context.config.frameLimit / 2u);
            }
            return;
        }
    }

    void StarvationLoadDeleter::operator()(BackgroundCookLoad* load) const noexcept {
        delete load;
    }

    void StarvationLoadDeleter::operator()(FrameTaskProbe* probe) const noexcept {
        delete probe;
    }

    void QualificationHarness::startStarvationLoad(AppStartupContext& context) {
        if (options_.backgroundCookSource.empty() && !options_.frameTaskProbe) {
            return;
        }
        // The engine's task system; the harness runs on its main thread.
        Tasks::TaskSystem* const tasks = Tasks::TaskSystem::forCurrentThread();
        if (tasks == nullptr) {
            throw std::runtime_error(
                "The starvation test needs the engine task system");
        }
        if (options_.frameTaskProbe) {
            const uint64_t frames = context.config.frameLimit != 0
                ? context.config.frameLimit : 100'000u;
            frameTaskProbe_.reset(new FrameTaskProbe(*tasks,
                static_cast<size_t>(frames)));
        }
        if (!options_.backgroundCookSource.empty()) {
            // A relative source resolves under the project asset root, else the
            // local asset library (licensed third-party content); the cook key
            // is root-relative either way.
            backgroundCook_.reset(new BackgroundCookLoad(*tasks,
                ProjectAssetRoots::current().resolveRoot(
                    options_.backgroundCookSource).path,
                options_.backgroundCookSource));
            backgroundCook_->start();
        }
    }

    void QualificationHarness::finishStarvationLoad() {
        if (backgroundCook_) {
            backgroundCook_->stop();
            std::cout << "IRIDIUM_BACKGROUND_COOK "
                << backgroundCook_->reportJson() << '\n';
            backgroundCook_.reset();
        }
        if (frameTaskProbe_) {
            std::cout << "IRIDIUM_FRAME_TASK_PROBE "
                << frameTaskProbe_->reportJson() << '\n';
            frameTaskProbe_.reset();
        }
    }

    void QualificationHarness::allocateTableScaleProbes(
        AppStartupContext& context) {
        IRenderBackend& backend = *context.backend;
        if (options_.validateTextureTableScale != 0) {
            constexpr std::array<std::byte, 4>
                texturePixel{
                    std::byte{ 0x3f },
                    std::byte{ 0x7f },
                    std::byte{ 0xbf },
                    std::byte{ 0xff },
                };
            const TextureDesc probe{
                .width = 1,
                .height = 1,
                .format = TextureFormat::RGBA8_UNorm,
            };
            textureScaleProbeTextures_.reserve(
                options_.validateTextureTableScale);
            for (uint32_t index = 0;
                index < options_.validateTextureTableScale; ++index) {
                textureScaleProbeTextures_.push_back(
                    backend.allocateTexture(probe, texturePixel));
            }
            std::cout
                << "IRIDIUM_TEXTURE_TABLE_SCALE "
                << "{\"resident_views\":"
                << textureScaleProbeTextures_.size()
                << ",\"resident_samplers\":"
                << textureScaleProbeTextures_.size()
                << ",\"indexed\":true}\n";
        }
        if (options_.validateMaterialTableScale != 0) {
            constexpr std::array<std::byte, 4>
                whitePixel{
                    std::byte{ 0xff },
                    std::byte{ 0xff },
                    std::byte{ 0xff },
                    std::byte{ 0xff },
                };
            materialScaleProbeTexture_ = backend.allocateTexture(
                TextureDesc{
                    .width = 1,
                    .height = 1,
                    .format = TextureFormat::RGBA8_UNorm,
                },
                whitePixel);
            CanonicalMaterialAsset probe{};
            probe.name = "m3.7-material-scale-probe";
            probe.packed.closureClass = static_cast<uint32_t>(
                MaterialClosureClass::StandardDeferred);
            probe.packed.baseColorFactor = { 1.0f, 1.0f, 1.0f, 1.0f };
            probe.packed.metallicRoughnessIorSpecular = {
                0.0f, 1.0f, 1.5f, 1.0f };
            probe.packed.specularColorNormalScale = {
                1.0f, 1.0f, 1.0f, 1.0f };
            probe.packed.diffuseFactor = { 1.0f, 1.0f, 1.0f, 1.0f };
            probe.packed.specularGlossinessFactorGloss = {
                1.0f, 1.0f, 1.0f, 1.0f };
            probe.packed.emissiveFactorStrength = {
                0.0f, 0.0f, 0.0f, 1.0f };
            probe.packed.surfaceParameters = { 1.0f, 0.5f, 0.0f, 0.0f };
            probe.textures.fill(materialScaleProbeTexture_);
            probe.packed.textureIndices.fill(
                materialScaleProbeTexture_.getIndex());
            materialScaleProbeMaterials_.reserve(
                options_.validateMaterialTableScale);
            for (uint32_t index = 0;
                index < options_.validateMaterialTableScale; ++index) {
                materialScaleProbeMaterials_.push_back(
                    backend.allocateCanonicalMaterial(probe).material);
            }
            std::cout
                << "IRIDIUM_MATERIAL_TABLE_SCALE "
                << "{\"resident_records\":"
                << materialScaleProbeMaterials_.size()
                << ",\"indexed\":true}\n";
        }
    }

    void QualificationHarness::checkPreconditions(AppStartupContext& context) {
        const ApplicationConfig& config = context.config;
        const std::shared_ptr<ModelAsset>& mainModel = context.mainModel;
        const RenderExtent renderExtent = context.renderExtent;
        if (capturesFrames(options_)) {
            if (!benchmark_ && !config.editorAssetViewerGuid) {
                throw std::invalid_argument(
                    "Deterministic frame capture requires --benchmark or "
                    "--open-asset-viewer.");
            }
            if (options_.captureFrameIndex && config.frameLimit != 0 &&
                *options_.captureFrameIndex >= config.frameLimit) {
                throw std::invalid_argument(
                    "--capture-frame must be lower than the measured frame limit.");
            }
            if (options_.captureFrameRange && config.frameLimit != 0 &&
                options_.captureFrameRange->last >= config.frameLimit) {
                throw std::invalid_argument(
                    "--capture-frames must end below the measured frame limit.");
            }
        }
        if (options_.benchmarkHoldFrame && !benchmark_) {
            throw std::invalid_argument(
                "--benchmark-hold-frame requires --benchmark.");
        }
        if (options_.validateDepthPyramidCapture && config.frameLimit == 0u) {
            throw std::invalid_argument(
                "--validate-depth-pyramid-capture requires a bounded measured frame limit.");
        }
        if (options_.validateDepthPyramidResize) {
            if (config.frameLimit < 10u) {
                throw std::invalid_argument(
                    "--validate-depth-pyramid-resize requires at least ten measured frames.");
            }
            if (!benchmark_) {
                throw std::invalid_argument(
                    "--validate-depth-pyramid-resize requires a benchmark fixture.");
            }
            if (renderExtent.width != 1280u || renderExtent.height != 720u) {
                throw std::invalid_argument(
                    "--validate-depth-pyramid-resize requires the deterministic 1280x720 base extent.");
            }
            depthPyramidResizeValidation_.originalExtent = renderExtent;
        }
        const uint32_t layeredValidationModeCount =
            (options_.validateOrdinary2Capture ? 1u : 0u) +
            (options_.validateOrdinary2Fallback ? 1u : 0u) +
            (options_.validateOrdinary2Resize ? 1u : 0u) +
            (options_.validateWeightedOitResize ? 1u : 0u) +
            (options_.validateDeepLayeredCapture ? 1u : 0u) +
            (options_.validateDeepLayeredLifecycle ? 1u : 0u);
        if (layeredValidationModeCount > 1u) {
            throw std::invalid_argument(
                "Transparency capture, fallback, resize, and deep validations are mutually exclusive.");
        }
        if (options_.validateOrdinary2Capture) {
            if (config.frameLimit == 0u) {
                throw std::invalid_argument(
                    "--validate-ordinary2-capture requires a bounded measured frame limit.");
            }
            if (!mainModel ||
                !modelRequiresOrdinary2LayeredInterfaces(*mainModel)) {
                throw std::invalid_argument(
                    "--validate-ordinary2-capture requires a startup model with Ordinary2 layered interfaces.");
            }
        }
        if (options_.validateOrdinary2Fallback) {
            if (config.frameLimit == 0u) {
                throw std::invalid_argument(
                    "--validate-ordinary2-fallback requires a bounded measured frame limit.");
            }
            if (!mainModel) {
                throw std::invalid_argument(
                    "--validate-ordinary2-fallback requires a startup model.");
            }
            const Ordinary2FallbackModelStats stats =
                ordinary2FallbackModelStats(*mainModel);
            if (stats.transparentSubmeshes == 0u ||
                stats.requestedLayeredCandidates !=
                    stats.transparentSubmeshes ||
                stats.fallbackThinGlassSubmeshes !=
                    stats.transparentSubmeshes ||
                stats.fallbackFlaggedSubmeshes !=
                    stats.transparentSubmeshes ||
                stats.topologyRequiredSubmeshes !=
                    stats.transparentSubmeshes ||
                stats.layeredGlassSubmeshes != 0u ||
                modelRequiresOrdinary2LayeredInterfaces(*mainModel) ||
                !modelRequiresRefractionPyramids(*mainModel)) {
                throw std::invalid_argument(
                    "--validate-ordinary2-fallback requires only topology-rejected LayeredGlass candidates resolved to ThinGlass.");
            }
        }
        if (options_.validateOrdinary2Resize) {
            if (config.frameLimit < 6u) {
                throw std::invalid_argument(
                    "--validate-ordinary2-resize requires at least six measured frames.");
            }
            if (!benchmark_ || !mainModel ||
                !modelRequiresOrdinary2LayeredInterfaces(*mainModel)) {
                throw std::invalid_argument(
                    "--validate-ordinary2-resize requires a benchmark startup model with Ordinary2 layered interfaces.");
            }
            if (renderExtent.width != 1280u ||
                renderExtent.height != 720u) {
                throw std::invalid_argument(
                    "--validate-ordinary2-resize requires the deterministic 1280x720 base extent.");
            }
            ordinary2ResizeValidation_.originalExtent = renderExtent;
        }
        if (options_.validateWeightedOitResize) {
            if (config.frameLimit < 6u) {
                throw std::invalid_argument(
                    "--validate-weighted-oit-resize requires at least six measured frames.");
            }
            if (!benchmark_ || !mainModel ||
                !modelRequiresWeightedOit(*mainModel)) {
                throw std::invalid_argument(
                    "--validate-weighted-oit-resize requires a benchmark startup model with WeightedOIT work.");
            }
            if (renderExtent.width != 1280u ||
                renderExtent.height != 720u) {
                throw std::invalid_argument(
                    "--validate-weighted-oit-resize requires the deterministic 1280x720 base extent.");
            }
            weightedOitResizeValidation_.originalExtent = renderExtent;
        }
        if (options_.validateDeepLayeredCapture) {
            if (config.frameLimit == 0u) {
                throw std::invalid_argument(
                    "--validate-deep-layered-capture requires a bounded measured frame limit.");
            }
            const bool hasRequestedTier = mainModel &&
                (options_.deepLayeredCaptureQuality ==
                        TransparencyQuality::Hero4
                    ? modelRequiresHero4LayeredInterfaces(*mainModel)
                    : modelRequiresCinematic8LayeredInterfaces(*mainModel));
            if (!benchmark_ || !hasRequestedTier) {
                throw std::invalid_argument(
                    "--validate-deep-layered-capture requires a benchmark startup model with the selected deep layered quality.");
            }
        }
        if (options_.validateDeepLayeredLifecycle) {
            if (config.frameLimit < 250u) {
                throw std::invalid_argument(
                    "--validate-deep-layered-lifecycle requires at least 250 measured frames.");
            }
            const bool hasRequestedTier = mainModel &&
                (options_.deepLayeredCaptureQuality ==
                        TransparencyQuality::Hero4
                    ? modelRequiresHero4LayeredInterfaces(*mainModel)
                    : modelRequiresCinematic8LayeredInterfaces(*mainModel));
            if (!benchmark_ || !hasRequestedTier) {
                throw std::invalid_argument(
                    "--validate-deep-layered-lifecycle requires a benchmark startup model with the selected deep layered quality.");
            }
        }
    }

    void QualificationHarness::recordTopologyBaselines(
        AppStartupContext& context) {
        const FrameTopologyPreparation& topology = context.topology;
        std::cout << "IRIDIUM_FRAME_TOPOLOGY_PREWARM {\"requested\":"
            << (topology.requested ? "true" : "false")
            << ",\"changed\":"
            << (topology.changed ? "true" : "false")
            << ",\"duration_ns\":"
            << topology.durationNanoseconds << "}\n" << std::flush;
        if (options_.validateOrdinary2Resize) {
            ordinary2ResizeValidation_.initialRenderGraphRebuildCount =
                context.backend->getRuntimeInfo().renderGraphRebuildCount;
        }
        if (options_.validateWeightedOitResize) {
            weightedOitResizeValidation_.initialRenderGraphRebuildCount =
                context.backend->getRuntimeInfo().renderGraphRebuildCount;
        }
        if (options_.validateDepthPyramidResize) {
            depthPyramidResizeValidation_.initialRenderGraphRebuildCount =
                context.backend->getRuntimeInfo().renderGraphRebuildCount;
        }
    }

    void QualificationHarness::allocateResidencyChurnProbe(
        AppStartupContext& context) {
        const ApplicationConfig& config = context.config;
        if (!options_.validateTextureResidencyChurn) return;
        if (config.frameLimit != 0 &&
            config.warmupFrameCount + config.frameLimit < 3) {
            throw std::invalid_argument(
                "Texture residency churn validation requires at least three frames");
        }
        const TextureDesc probeDesc{
            .width = 512,
            .height = 512,
            .format = TextureFormat::RGBA8_UNorm,
            .usageClass = TextureUsageClass::Sampled2D,
        };
        constexpr size_t ProbeUploadBudgetBytes = 1u * 1024u * 1024u;
        residencyProbePixels_.resize(ProbeUploadBudgetBytes);
        for (size_t offset = 0; offset < ProbeUploadBudgetBytes;
            offset += 4) {
            residencyProbePixels_[offset] = std::byte{ 0x3f };
            residencyProbePixels_[offset + 1] = std::byte{ 0x7f };
            residencyProbePixels_[offset + 2] = std::byte{ 0xbf };
            residencyProbePixels_[offset + 3] = std::byte{ 0xff };
        }
        residencyProbeTexture_ = context.backend->allocateTexture(
            probeDesc, residencyProbePixels_);
    }

    void QualificationHarness::onFrameBegin(FrameBeginPhase phase,
        AppFrameContext& context) {
        switch (phase) {
        case FrameBeginPhase::PreSceneUpdate:
            if (allocationTrace_) {
                allocationTrace_->onFrameBegin(
                    context.measuredFrameIndex.has_value(),
                    context.measuredFrameIndex.value_or(0u));
            }
            // Between frames: write the sequence captures whose slots have
            // retired, so at most the frames in flight hold capture pixels.
            if (options_.captureFrameRange) {
                streamCompletedCaptures(context.config, context.backend, false);
            }
            {
                // M7.9.4: harness time in an event frame, apart from the
                // engine work the event causes.
                CpuScope scriptedScope(context.profiler,
                    "cpu.qualification.scripted_changes");
                updateScriptedChanges(context);
            }
            updateBenchmarkState(context);
            return;
        case FrameBeginPhase::PostSceneUpdate: {
            const bool isMeasuredFrame = context.measuredFrameIndex.has_value();
            const uint64_t measured = context.measuredFrameIndex.value_or(0u);
            // M9 G7: before this frame's probe-capture finalize.
            if (options_.probeFinalizeDrain) {
                CpuScope drainScope(context.profiler, "cpu.qualification.probe_drain");
                (void)backend_->drainReflectionProbeCaptures();
            }
            if (frameTaskProbe_) {
                CpuScope probeScope(context.profiler, "cpu.task.probe");
                frameTaskProbe_->runFrame(isMeasuredFrame);
            }
            if (isMeasuredFrame && options_.validateOrdinary2Resize) {
                updateOrdinary2ResizeValidation(context, measured);
            }
            if (isMeasuredFrame && options_.validateWeightedOitResize) {
                updateWeightedOitResizeValidation(context, measured);
            }
            if (isMeasuredFrame && options_.validateDepthPyramidResize) {
                updateDepthPyramidResizeValidation(context, measured);
            }
            const bool validateDeepLayeredLifecycle = isMeasuredFrame &&
                options_.validateDeepLayeredLifecycle &&
                updateDeepLayeredLifecycleValidation(context, measured);

            frame_ = {};
            frame_.captureId = isMeasuredFrame &&
                    captureSelectsFrame(options_, measured)
                ? std::optional<uint64_t>(measured)
                : std::nullopt;
            // After this frame's streaming step; its uploads are applied
            // when the backend frame opens, before any of its draws.
            if (options_.progressivePublication && assets_ != nullptr) {
                const bool pending = assets_->pendingTextureStreams() != 0 ||
                    assets_->pendingStagedRevisions() != 0;
                if (!pending && !textureStreamsDrainedFrame_)
                    textureStreamsDrainedFrame_ = context.applicationFrameIndex;
                if (pending && frame_.captureId)
                    ++capturesWithPendingTextureStreams_;
            }
            frame_.ordinary2Validation = isMeasuredFrame &&
                ((options_.validateOrdinary2Capture && measured == 0u) ||
                    (options_.validateOrdinary2Resize && measured == 5u));
            frame_.deepLayeredValidation = isMeasuredFrame &&
                ((options_.validateDeepLayeredCapture && measured == 0u) ||
                    validateDeepLayeredLifecycle);
            frame_.depthPyramidValidation = isMeasuredFrame &&
                options_.validateDepthPyramidCapture && measured == 0u;
            context.requests.suppressGridOverlay =
                benchmark_.has_value() || frame_.captureId.has_value();
            if (options_.physicalCamera || options_.lens || options_.naturalVignette) {
                CameraComponent lens{};
                lens.physicalEnabled = true;
                if (options_.physicalCamera) {
                    lens.apertureFNumber = (*options_.physicalCamera)[0];
                    lens.shutterSeconds = (*options_.physicalCamera)[1];
                    lens.iso = (*options_.physicalCamera)[2];
                    lens.exposureInfluence = (*options_.physicalCamera)[3];
                }
                else {
                    // M9c C8: a lens alone drives depth of field only.
                    lens.driveExposure = false;
                    lens.driveMotionBlur = false;
                }
                // M9c C9: the natural vignette only when asked for.
                lens.driveVignette = options_.naturalVignette.has_value();
                lens.vignetteStrength = options_.naturalVignette.value_or(1.0f);
                if (options_.lens) {
                    const std::array<float, 5>& v = *options_.lens;
                    lens.apertureFNumber = v[0];
                    lens.focusDistanceMeters = v[1];
                    lens.apertureBlades = static_cast<int32_t>(v[2]);
                    lens.bladeCurvature = v[3];
                    lens.bladeRotationDegrees = v[4];
                    lens.driveDepthOfField = true;
                }
                else {
                    lens.driveDepthOfField = false;
                }
                context.requests.freeCameraLens = lens;
            }
            context.requests.outputScreenshot = isMeasuredFrame &&
                options_.outputScreenshotFrame == measured;
            return;
        }
        case FrameBeginPhase::BackendFrameOpened:
            updateTextureResidencyChurn(context);
            // Every request is consumed by a backend hook later in this
            // frame's recording (validation readbacks during the forward
            // submission, the scene-linear capture when scene color is
            // complete, final-output captures after the output pass), so
            // arming them as soon as the frame is open is equivalent to the
            // pre-R2.9 calls made right before those points.
            if (frame_.ordinary2Validation) {
                backend_->armOrdinary2CaptureValidation(0u);
            }
            if (frame_.deepLayeredValidation) {
                backend_->armDeepLayeredCaptureValidation(
                    0u, options_.deepLayeredCaptureQuality);
            }
            if (frame_.depthPyramidValidation) {
                backend_->armDepthPyramidCaptureValidation(0u);
            }
            // M9.5: every frame, warmup included (the adaptation starts at
            // the view's first turn).
            if (options_.exposureTrace) {
                backend_->armExposureReadback(context.applicationFrameIndex);
            }
            if (frame_.captureId) {
                backend_->armFrameCapture(*frame_.captureId,
                    options_.capturePoint);
                captureFrames_.push_back(CaptureFrameRecord{
                    .captureId = *frame_.captureId,
                    .applicationFrameIndex = context.applicationFrameIndex,
                });
            }
            return;
        }
    }

    void QualificationHarness::onFrameSubmit(FrameSubmitPoint,
        AppFrameContext& context) {
        // The captured frame's own view record (built after
        // BackendFrameOpened, so read here, during its submission).
        if (!frame_.captureId || context.renderFrame == nullptr ||
            captureFrames_.empty()) return;
        CaptureFrameRecord& record = captureFrames_.back();
        if (record.captureId != *frame_.captureId || record.jitter) return;
        const ViewTransportRecord& view = context.renderFrame->view;
        const uint32_t flags = view.temporalInfo.z;
        record.jitter = CaptureTemporalJitter{
            .enabled = (flags & ViewTemporalJitterActive) != 0u,
            .sequenceLength = std::clamp(
                context.config.temporalJitterSequenceLength, 1u,
                MaximumTemporalJitterSequenceLength),
            .sequenceIndex = view.temporalInfo.x,
            .offsetPixels = {
                static_cast<double>(view.jitter.x) * view.renderInfo.x / 2.0,
                static_cast<double>(view.jitter.y) * view.renderInfo.y / 2.0 },
            .offsetNdc = { view.jitter.x, view.jitter.y },
            .turnsSinceCut = view.temporalInfo.y,
            .historyReset = (flags & ViewTemporalHistoryReset) != 0u,
        };
    }

    void QualificationHarness::streamCompletedCaptures(
        const ApplicationConfig& config, const IRenderBackend& backend,
        bool waitForPending) {
        std::vector<FrameCapture> captures =
            backend_->collectFrameCaptures(waitForPending);
        // M9c C2: HDR screenshot files are converted as the images are
        // written, so they need the effective transport now.
        const bool hdrFiles = std::ranges::any_of(options_.captureImageFormats,
            [](CaptureImageFormat format) { return format != CaptureImageFormat::Pfm; });
        const std::optional<Color::OutputTransport> effectiveTransport = hdrFiles &&
            !captures.empty()
            ? std::optional(backend.getRuntimeInfo().effectiveOutputTransportMode)
            : std::nullopt;
        // Slots drain in slot order at the final wait; write in frame order.
        std::ranges::sort(captures, {}, &FrameCapture::captureId);
        for (FrameCapture& capture : captures) {
            // M9c C8: accumulation references sum the range and write its average once.
            if (options_.captureAccumulate) {
                const CaptureFrameRange& range = *options_.captureFrameRange;
                accumulateCapture(capture);
                if (capture.captureId != range.frame(range.count() - 1u)) continue;
                const double scale = 1.0 / static_cast<double>(accumulatedCaptures_);
                capture.rowPitchBytes = capture.width * 4u * static_cast<uint32_t>(sizeof(float));
                capture.pixels.assign(static_cast<size_t>(capture.rowPitchBytes) * capture.height,
                    std::byte{ 0 });
                for (size_t index = 0; index < accumulatedPixels_.size(); ++index) {
                    const float value = static_cast<float>(accumulatedPixels_[index] * scale);
                    std::memcpy(capture.pixels.data() + index * sizeof(float), &value,
                        sizeof(float));
                }
                accumulatedPixels_ = {};
            }
            if (!streamedCaptures_.empty() &&
                capture.captureId <= streamedCaptures_.back().captureId) {
                throw std::runtime_error(
                    "Capture sequence readbacks completed out of order.");
            }
            CaptureArtifactMetadata naming{};
            naming.requireSpatialSignal = options_.requireCaptureSignal;
            setCaptureNaming(naming, config, capture.captureId);
            if (effectiveTransport)
                setCaptureDisplay(naming, config, *effectiveTransport);
            PendingCaptureImage image = writeCaptureImage(
                options_.captureDirectory, capture, naming);
            capture.pixels = {};
            try {
                streamedCaptures_.push_back(std::move(image));
            }
            catch (...) {
                discardCaptureImage(image);
                throw;
            }
        }
    }

    void QualificationHarness::accumulateCapture(const FrameCapture& capture) {
        if (capture.pixelFormat != FrameCapturePixelFormat::Rgba32Float)
            throw std::runtime_error(
                "--capture-accumulate requires float (scene-linear or HDR) captures.");
        const size_t values = static_cast<size_t>(capture.width) * capture.height * 4u;
        if (accumulatedCaptures_ == 0u) accumulatedPixels_.assign(values, 0.0);
        else if (accumulatedPixels_.size() != values)
            throw std::runtime_error("--capture-accumulate captures changed size.");
        for (uint32_t y = 0; y < capture.height; ++y) {
            const std::byte* row = capture.pixels.data() +
                static_cast<size_t>(y) * capture.rowPitchBytes;
            double* sum = accumulatedPixels_.data() + static_cast<size_t>(y) * capture.width * 4u;
            for (uint32_t index = 0; index < capture.width * 4u; ++index) {
                float value = 0.0f;
                std::memcpy(&value, row + index * sizeof(float), sizeof(float));
                sum[index] += value;
            }
        }
        ++accumulatedCaptures_;
    }

    void QualificationHarness::verifyCaptureSequence() const {
        const CaptureFrameRange& range = *options_.captureFrameRange;
        if (options_.captureAccumulate) {   // M9c C8: one averaged image
            if (accumulatedCaptures_ != range.count() || streamedCaptures_.size() != 1u ||
                streamedCaptures_.front().captureId != range.frame(range.count() - 1u))
                throw std::runtime_error("The requested measured frames did not produce "
                    "exactly " + std::to_string(range.count()) + " accumulated captures (got " +
                    std::to_string(accumulatedCaptures_) + ").");
            return;
        }
        bool exact = streamedCaptures_.size() == range.count();
        for (uint64_t index = 0; exact && index < streamedCaptures_.size(); ++index) {
            exact = streamedCaptures_[index].captureId == range.frame(index);
        }
        if (!exact) {
            throw std::runtime_error("The requested measured frames did not produce "
                "exactly " + std::to_string(range.count()) +
                " captures in order (got " +
                std::to_string(streamedCaptures_.size()) + ").");
        }
    }

    void QualificationHarness::discardStreamedCaptures() noexcept {
        for (const PendingCaptureImage& image : streamedCaptures_) {
            discardCaptureImage(image);
        }
        streamedCaptures_.clear();
    }

    void QualificationHarness::onFrameEnd(AppFrameContext& context) {
        updateOutputTransportValidation(context);
    }

    void QualificationHarness::onShutdown(ShutdownPhase phase,
        AppShutdownContext& context) {
        switch (phase) {
        case ShutdownPhase::RunComplete:
            if (options_.progressivePublication) {
                std::cout << "IRIDIUM_TEXTURE_STREAMING {\"drained_frame\":"
                    << (textureStreamsDrainedFrame_
                        ? std::to_string(*textureStreamsDrainedFrame_)
                        : std::string("null"))
                    << ",\"captures_with_pending\":"
                    << capturesWithPendingTextureStreams_ << "}\n";
            }
            if (allocationTrace_) {
                std::cout << "IRIDIUM_ALLOCATION_TRACE "
                    << allocationTrace_->finishJson() << '\n';
                allocationTrace_.reset();
            }
            finishStarvationLoad();
            finishScriptedChanges(context);
            reportRunMetrics(context);
            collectEndOfRunValidations(context);
            return;
        case ShutdownPhase::ReleaseResources:
            // A failed run skips RunComplete; the load stops before the
            // task system does.
            backgroundCook_.reset();
            frameTaskProbe_.reset();
            allocationTrace_.reset();
            releaseScriptedChangeResources(context);
            releaseProbeResources(context);
            // A failed run commits no sequence sidecar; its images go too.
            if (!context.completed) discardStreamedCaptures();
            return;
        case ShutdownPhase::Finalize: {
            if (!completedCapture_ && streamedCaptures_.empty() &&
                options_.cpuProfileOutput.empty())
                return;
            const SystemProfile systemProfile = querySystemProfile();
            const std::vector<CaptureArtifactPaths> captureArtifacts =
                exportCaptureArtifacts(context, systemProfile);
            exportCpuProfile(context, systemProfile, captureArtifacts);
            return;
        }
        }
    }

} // namespace Iridium
