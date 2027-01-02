#pragma once

// Qualification-owned command-line options (M7R R2.9): validators, table-scale
// and stress generators, benchmark fixtures, reference routes and oracles,
// frame capture and run-report output. They exist only in
// IRIDIUM_QUALIFICATION=ON builds; ApplicationConfig keeps the runtime,
// editor and renderer options.
//
// The Application still needs a few of these at run time (the reference
// routes, the WeightedOIT order seed and the resident LOD floor). The harness
// passes them through AppRunPolicy::routing, so production code never reads
// this struct.

#include "capture/HdrImageWriters.h"
#include "core/cli/CliOptionRegistry.h"
#include "core/types/FrameCapture.h"
#include "material/TransparencyPolicy.h"

#include <array>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Iridium {

    struct ApplicationConfig;

    // M9 G6c --capture-frames FIRST:LAST[:STEP]: measured-frame indices,
    // inclusive, every STEP-th frame from FIRST.
    struct CaptureFrameRange {
        uint64_t first = 0;
        uint64_t last = 0;
        uint64_t step = 1;

        [[nodiscard]] bool contains(uint64_t measuredFrame) const noexcept {
            return measuredFrame >= first && measuredFrame <= last &&
                (measuredFrame - first) % step == 0u;
        }
        [[nodiscard]] uint64_t count() const noexcept {
            return (last - first) / step + 1u;
        }
        // The i-th selected measured frame (i < count()).
        [[nodiscard]] uint64_t frame(uint64_t index) const noexcept {
            return first + index * step;
        }
    };

    // Parses "FIRST:LAST" or "FIRST:LAST:STEP" (unsigned decimal, FIRST <=
    // LAST, STEP >= 1). Throws std::invalid_argument with the option's
    // message otherwise.
    [[nodiscard]] CaptureFrameRange parseCaptureFrameRange(std::string_view text);

    struct QualificationOptions {
        // Benchmark fixtures.
        std::string benchmarkId;
        std::filesystem::path benchmarkManifest;
        // M7C P1 --benchmark-model-artifact PATH (repeatable): cooked model
        // artifacts beyond --cooked-model-artifact for a multi-model fixture.
        // Each is matched to a fixture source by asset identity, not order.
        std::vector<std::filesystem::path> benchmarkModelArtifacts;
        bool selectBenchmarkEntity = false;
        bool disableBenchmarkLocalShadows = false;
        uint64_t weightedOitOrderSeed = 0;
        // M9 G6c --benchmark-hold-frame F: every benchmark-evaluated state
        // (camera pose, composition and instance motion, view history-reset
        // revision, visibility steps) is evaluated at min(frame, F). Frames
        // are benchmark frames, which are application frames: warmup frames
        // count, so measured frame m is benchmark frame warmup + m.
        std::optional<uint64_t> benchmarkHoldFrame;
        // M9c C7 --benchmark-shutter-samples N,SHUTTER (with a hold frame): the
        // shutter-accumulation reference. Each frame after the hold poses the held
        // frame at one of N stratified instants across a shutter of SHUTTER frames
        // centred on it (the strata permuted so any N consecutive frames cover all
        // of them once); averaging N captured frames gives the motion-blur ground
        // truth.
        uint32_t benchmarkShutterSamples = 0;
        double benchmarkShutterFrames = 0.0;
        // M9c C8 --benchmark-aperture-samples N (with a hold frame and a lens): the
        // aperture-accumulation reference. Each frame after the hold moves the camera
        // to one of N stratified points of the lens's aperture (the --qualification-lens
        // shape, its size matching the thin-lens circle of confusion) and shears the
        // projection so the focus plane stays fixed (the strata permuted as the shutter
        // samples); averaging N captured frames gives the depth-of-field ground truth.
        uint32_t benchmarkApertureSamples = 0;
        // M7.8 --benchmark-light-samples N,SUN_DEGREES (with a hold frame): the
        // light-area accumulation reference. Each frame after the hold moves every
        // light to one of N stratified points of its emitting area: a directional
        // light's direction over a disc of SUN_DEGREES angular diameter, a spot or
        // point light's position inside its source sphere (sourceRadiusMeters).
        // Rendered with hard shadows and averaged over N captured frames, this is
        // the penumbra ground truth (strata permuted as the shutter samples).
        uint32_t benchmarkLightSamples = 0;
        float benchmarkLightSunDiameterDegrees = 0.0f;

        // Reference routes.
        bool forceDirectGBufferReference = false;
        bool forceDirectShadowReference = false;
        bool forceDirectProbeCaptureReference = false;
        uint32_t gpuLodMinimumResidentLevel = 0;
        // M7.9.3c: off loads every texture in full (the byte-identity
        // reference); on streams finer mip levels within the budgets.
        bool progressivePublication = false;
        uint64_t textureStreamBudgetMib = 64;
        uint64_t textureStreamBudgetMicroseconds = 1000;

        // Oracles.
        bool shadowIndirectQualificationOracle = false;
        bool gpuLodQualificationOracle = false;
        bool probeLodQualificationOracle = false;
        bool virtualShadowDepthQualificationOracle = false;
        bool depthOcclusionQualificationOracle = false;
        // Hash every GPU-driven compaction stream per view/slot/frame
        // (VulkanIndirectStreamDigest); observes only, changes no work.
        bool indirectStreamDigest = false;
        // M7R R5c.1/R5c.2: recompute the retired per-frame caster hashes and
        // compare their change frames with the backend's revisions
        // (VulkanCasterRevisionOracle); observes only, changes no work.
        bool casterRevisionOracle = false;
        // M7R R5c.5: run the full-walk GPU-scene observation beside the
        // change-driven one every frame and fail on any difference
        // (ExtractionVerifier); observes only, changes no work.
        bool extractionVerifier = false;
        // M7R R4b.5: fill every render-graph alias heap with a NaN pattern at
        // frame start (--qualification-alias-poison; implies aliasing on).
        bool aliasPoison = false;

        // Validators.
        bool validateDepthPyramidCapture = false;
        bool validateDepthPyramidResize = false;
        bool validateTextureResidencyChurn = false;
        bool validateReflectionProbes = false;
        bool validateOrdinary2Capture = false;
        bool validateOrdinary2Fallback = false;
        bool validateOrdinary2Resize = false;
        bool validateWeightedOitResize = false;
        bool validateDeepLayeredCapture = false;
        bool validateDeepLayeredLifecycle = false;
        bool validateOutputTransportSwitch = false;
        TransparencyQuality deepLayeredCaptureQuality =
            TransparencyQuality::Hero4;
        uint32_t validateTextureTableScale = 0;
        uint32_t validateMaterialTableScale = 0;
        uint32_t validateLightTableScale = 0;
        uint32_t clusterStressLightCount = 0;

        // Frame capture and run report.
        std::optional<uint64_t> captureFrameIndex;
        // M9 G6c capture sequence (exclusive with captureFrameIndex): one
        // artifact per selected measured frame, streamed to disk as each
        // readback completes.
        std::optional<CaptureFrameRange> captureFrameRange;
        bool requireCaptureSignal = false;
        FrameCapturePoint capturePoint = FrameCapturePoint::SceneLinear;
        // M9c C2 --capture-format LIST: the files of each capture, unique, in
        // canonical order (pfm, jxr, png-pq). The PFM is always written and
        // stays the hashed image; jxr and png-pq are HDR screenshots written
        // beside it for final-output captures of an HDR transport.
        std::vector<CaptureImageFormat> captureImageFormats{ CaptureImageFormat::Pfm };
        std::filesystem::path captureDirectory;
        std::filesystem::path cpuProfileOutput;
        std::string cacheState = "unspecified";

        // M7R R4c.0 hitch scenario: deterministic mid-run scene changes
        // (qualification/harness/ScriptedChanges.h). Empty runs no changes.
        std::filesystem::path scriptedChanges;

        // M7R R5b.3 cook-while-render starvation test
        // (qualification/harness/StarvationLoad.h): re-cook this source (DDC
        // bypassed) in a loop of Background tasks for the whole run, and join
        // a fixed frame-critical parallelFor every frame.
        std::filesystem::path backgroundCookSource;
        bool frameTaskProbe = false;

        // M7R R5c.8: record a call stack for every steady-frame allocation
        // (qualification/harness/AllocationTrace.h).
        bool allocationTrace = false;
        // M9 G7: deterministic probe-capture publication.
        bool probeFinalizeDrain = false;
        // M9.5: read back the adapted exposure and histogram summary of every
        // frame (auto-exposure only) and print them at the end of the run.
        bool exposureTrace = false;
        // M9c C1d: give the free camera these true camera settings (f-number,
        // shutter seconds, ISO, exposure influence) with physical exposure on.
        std::optional<std::array<float, 4>> physicalCamera;
        // M9c C8: give the free camera this lens (f-number, focus distance in metres,
        // aperture blades, blade curvature, blade rotation in degrees) with its true
        // settings driving depth of field (and nothing else, unless
        // --qualification-physical-camera is also given; the lens's f-number wins).
        std::optional<std::array<float, 5>> lens;
        // M9c C9 --qualification-vignette STRENGTH: the free camera's true settings
        // drive the natural vignette at this strength (0..1; its f-number from
        // --qualification-lens or --qualification-physical-camera, else 2.8). Without it
        // evidence cameras never vignette.
        std::optional<float> naturalVignette;
        // M9c C8 --capture-accumulate: a --capture-frames range is averaged (scene-linear
        // float captures) into one image, written for the range's last frame, instead of
        // one image per frame (accumulation references without per-frame files).
        bool captureAccumulate = false;
        // M9c C5b: a global post-process volume carrying this grade (JSON with the
        // project file's "grading" fields), so a benchmark exercises the per-pixel
        // volume grade.
        std::optional<std::filesystem::path> volumeGradeFile;
        // M9c C3: the editor's File > Save Screenshot at this measured frame
        // (the product path; files in out/screenshots/).
        std::optional<uint64_t> outputScreenshotFrame;
        // M7.10.D: report a fabricated VK_ERROR_DEVICE_LOST through the
        // device-loss diagnostics at backend frame N (0-based beginFrame
        // count) without losing the device; the run continues. The report's
        // fault and checkpoint queries formally require a lost device
        // (VUID-vkGetDeviceFaultInfoEXT-device-07336,
        // VUID-vkGetQueueCheckpointDataNV-queue-02025): run it without
        // validation. It uses the process's one report.
        std::optional<uint64_t> simulateDeviceLostReportFrame;
    };

    // Whether this run captures at all (--capture-frame or --capture-frames).
    [[nodiscard]] inline bool capturesFrames(
        const QualificationOptions& options) noexcept {
        return options.captureFrameIndex.has_value() ||
            options.captureFrameRange.has_value();
    }

    // Whether measured frame `measuredFrame` is captured.
    [[nodiscard]] inline bool captureSelectsFrame(
        const QualificationOptions& options, uint64_t measuredFrame) noexcept {
        if (options.captureFrameIndex)
            return *options.captureFrameIndex == measuredFrame;
        return options.captureFrameRange &&
            options.captureFrameRange->contains(measuredFrame);
    }

    // The benchmark frame whose state application frame `applicationFrame`
    // renders: itself, or the hold frame once it is reached.
    [[nodiscard]] inline uint64_t benchmarkStateFrameIndex(
        const QualificationOptions& options, uint64_t applicationFrame) noexcept {
        return options.benchmarkHoldFrame
            ? std::min(applicationFrame, *options.benchmarkHoldFrame)
            : applicationFrame;
    }

    // Registers the 46 qualification flags and their post-parse checks
    // (owner "qualification"). Flags that imply runtime or renderer behavior
    // also write `config`: --profile-cpu-output enables CPU profiling, the
    // VSM depth oracle enables the VSM resources and the depth-pyramid
    // validators enable the depth pyramid. The checks also read
    // config.outputTransport. Both objects must outlive registry.parse().
    void registerQualificationOptions(Cli::CliOptionRegistry& registry,
        QualificationOptions& options, ApplicationConfig& config);

} // namespace Iridium
