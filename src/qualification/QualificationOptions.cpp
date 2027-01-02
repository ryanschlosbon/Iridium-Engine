
// Qualification-owned command line (M7R R2.9): validators, table-scale and
// stress generators, benchmark fixtures, reference/oracle modes, frame capture
// and run-report output. Compiled only into iridium_qualification, so these
// flags do not exist in IRIDIUM_QUALIFICATION=OFF builds.
#include "qualification/QualificationOptions.h"

#include "app/ApplicationConfig.h"
#include "app/cli/ApplicationCliOptions.h"
#include "app/cli/CliValueParsers.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string>

namespace Iridium {

    namespace {

        using AppCli::addSwitch;
        using AppCli::addValueOption;
        using AppCli::parseUnsigned;

        // "<name> requires 1..<maximum> <unit>" table/stress generator counts.
        uint32_t parseGeneratorCount(std::string_view text, const char* option,
            uint64_t maximum, const char* range) {
            const uint64_t count = parseUnsigned(text, option);
            if (count == 0 || count > maximum) {
                throw std::invalid_argument(std::string(option) + " requires " + range);
            }
            return static_cast<uint32_t>(count);
        }

        constexpr const char* kCaptureFormatMessage =
            "--capture-format requires a comma-separated list of pfm, jxr, png-pq";
        constexpr const char* kCaptureFormatHdrMessage =
            "--capture-format jxr and png-pq require a capture request with "
            "--capture-point final-output and --output-transport scrgb, hdr10, or auto";

        // "pfm,jxr,png-pq": unique, canonical order, the PFM always included.
        std::vector<CaptureImageFormat> parseCaptureFormats(std::string_view text) {
            std::array<bool, 3> selected{ true, false, false };
            while (true) {
                const size_t comma = text.find(',');
                const std::optional<CaptureImageFormat> format =
                    parseCaptureImageFormat(text.substr(0, comma));
                if (!format) throw std::invalid_argument(kCaptureFormatMessage);
                selected[static_cast<size_t>(*format)] = true;
                if (comma == std::string_view::npos) break;
                text.remove_prefix(comma + 1);
            }
            std::vector<CaptureImageFormat> formats;
            for (size_t index = 0; index < selected.size(); ++index) {
                if (selected[index]) formats.push_back(static_cast<CaptureImageFormat>(index));
            }
            return formats;
        }

        constexpr const char* kCaptureFramesMessage =
            "--capture-frames requires FIRST:LAST[:STEP] measured-frame indices "
            "with FIRST <= LAST and STEP >= 1";

        // One unsigned decimal field of a frame range (no sign, no spaces).
        uint64_t parseRangeField(std::string_view text) {
            if (text.empty() || text.size() > 19u) {
                throw std::invalid_argument(kCaptureFramesMessage);
            }
            uint64_t value = 0;
            for (const char character : text) {
                if (character < '0' || character > '9') {
                    throw std::invalid_argument(kCaptureFramesMessage);
                }
                value = value * 10u + static_cast<uint64_t>(character - '0');
            }
            return value;
        }

    } // namespace

    CaptureFrameRange parseCaptureFrameRange(std::string_view text) {
        const size_t firstColon = text.find(':');
        if (firstColon == std::string_view::npos) {
            throw std::invalid_argument(kCaptureFramesMessage);
        }
        const std::string_view rest = text.substr(firstColon + 1u);
        const size_t secondColon = rest.find(':');
        CaptureFrameRange range{};
        range.first = parseRangeField(text.substr(0, firstColon));
        range.last = parseRangeField(rest.substr(0, secondColon));
        if (secondColon != std::string_view::npos) {
            range.step = parseRangeField(rest.substr(secondColon + 1u));
        }
        if (range.first > range.last || range.step == 0u) {
            throw std::invalid_argument(kCaptureFramesMessage);
        }
        return range;
    }

    void registerQualificationOptions(Cli::CliOptionRegistry& registry,
        QualificationOptions& options, ApplicationConfig& config) {
        const std::string_view owner = AppCli::kQualificationOwner;
        QualificationOptions& q = options;
        ApplicationConfig& c = config;

        addSwitch(registry, owner, "--validate-texture-residency-churn",
            "Exercise fallback and fence-delayed index reuse",
            [&q] { q.validateTextureResidencyChurn = true; });
        addSwitch(registry, owner, "--validate-reflection-probes",
            "Generate resident and renderable-owner probe fixtures",
            [&q] { q.validateReflectionProbes = true; });
        addSwitch(registry, owner, "--validate-ordinary2-capture",
            "Read back and verify the first measured Ordinary2 interfaces and local color",
            [&q] { q.validateOrdinary2Capture = true; });
        addSwitch(registry, owner, "--validate-ordinary2-fallback",
            "Verify invalid topology stays ThinGlass with no Ordinary2 atlas",
            [&q] { q.validateOrdinary2Fallback = true; });
        addSwitch(registry, owner, "--validate-ordinary2-resize",
            "Resize populated Ordinary2 targets and verify post-restore GPU pairing",
            [&q] { q.validateOrdinary2Resize = true; });
        addSwitch(registry, owner, "--validate-weighted-oit-resize",
            "Resize populated WeightedOIT targets and restore the base extent",
            [&q] { q.validateWeightedOitResize = true; });
        addSwitch(registry, owner, "--validate-deep-layered-capture",
            "Read back the selected deep tier and verify resolve/fallback handoff",
            [&q] { q.validateDeepLayeredCapture = true; });
        addSwitch(registry, owner, "--validate-deep-layered-lifecycle",
            "Retire/reactivate the selected deep tier twice, then verify GPU output",
            [&q] { q.validateDeepLayeredLifecycle = true; });
        addValueOption(registry, owner, "--deep-layered-validation-quality", "QUALITY",
            "Select hero4 (default) or cinematic8 validation",
            "--deep-layered-validation-quality requires hero4 or cinematic8",
            [&q](std::string_view value) {
                if (value == "hero4") {
                    q.deepLayeredCaptureQuality = TransparencyQuality::Hero4;
                }
                else if (value == "cinematic8") {
                    q.deepLayeredCaptureQuality = TransparencyQuality::Cinematic8;
                }
                else {
                    throw std::invalid_argument(
                        "--deep-layered-validation-quality requires hero4 or cinematic8");
                }
            });
        addValueOption(registry, owner, "--validate-texture-table-scale", "COUNT",
            "Grow and populate indexed view/sampler tables",
            "--validate-texture-table-scale requires a view count",
            [&q](std::string_view value) {
                q.validateTextureTableScale = parseGeneratorCount(value,
                    "--validate-texture-table-scale", 65'535, "1..65535 views");
            });
        addValueOption(registry, owner, "--validate-material-table-scale", "COUNT",
            "Grow and populate the indexed GPU material table",
            "--validate-material-table-scale requires a record count",
            [&q](std::string_view value) {
                q.validateMaterialTableScale = parseGeneratorCount(value,
                    "--validate-material-table-scale", 65'536, "1..65536 records");
            });
        addValueOption(registry, owner, "--validate-light-table-scale", "COUNT",
            "Grow and populate the GPU light record table",
            "--validate-light-table-scale requires a record count",
            [&q](std::string_view value) {
                q.validateLightTableScale = parseGeneratorCount(value,
                    "--validate-light-table-scale", 65'536, "1..65536 records");
            });
        addValueOption(registry, owner, "--cluster-stress-lights", "COUNT",
            "Generate a clustered local-light stress fixture",
            "--cluster-stress-lights requires a light count",
            [&q](std::string_view value) {
                q.clusterStressLightCount = parseGeneratorCount(value,
                    "--cluster-stress-lights", 65'536, "1..65536 lights");
            });
        addSwitch(registry, owner, "--benchmark-disable-local-shadows",
            "Disable castsShadows on generated spot/point benchmark lights",
            [&q] { q.disableBenchmarkLocalShadows = true; });
        addValueOption(registry, owner, "--profile-cpu-output", "PATH",
            "Collect and write JSON Lines telemetry",
            "--profile-cpu-output requires a path",
            [&q, &c](std::string_view value) {
                c.enableCpuProfiling = true;
                q.cpuProfileOutput = std::string(value);
            },
            true);
        addValueOption(registry, owner, "--cache-state", "NAME",
            "warm-steady-state, fresh-process-os-driver-cache-uncontrolled, or "
            "manually-cold-os-driver-cache",
            "--cache-state requires a state name",
            [&q](std::string_view state) {
                if (state != "warm-steady-state" &&
                    state != "fresh-process-os-driver-cache-uncontrolled" &&
                    state != "manually-cold-os-driver-cache") {
                    throw std::invalid_argument("Unknown cache state: " + std::string(state));
                }
                q.cacheState = state;
            });
        addSwitch(registry, owner, "--select-benchmark-entity",
            "Select the first deterministic fixture entity",
            [&q] { q.selectBenchmarkEntity = true; });
        addSwitch(registry, owner, "--validate-output-transport-switch",
            "Rebuild scRGB, HDR10, then SDR across frames",
            [&q] { q.validateOutputTransportSwitch = true; });
        addValueOption(registry, owner, "--benchmark", "ID",
            "Run a deterministic benchmark fixture",
            "--benchmark requires a fixture ID",
            [&q](std::string_view value) { q.benchmarkId = value; },
            true);
        addValueOption(registry, owner, "--benchmark-manifest", "PATH",
            "Override the M0 benchmark manifest",
            "--benchmark-manifest requires a path",
            [&q](std::string_view value) { q.benchmarkManifest = std::string(value); },
            true);
        addValueOption(registry, owner, "--benchmark-model-artifact", "PATH",
            "Load a further cooked model for a multi-model fixture (repeatable; "
            "matched to its source by asset identity)",
            "--benchmark-model-artifact requires a path",
            [&q](std::string_view value) {
                q.benchmarkModelArtifacts.emplace_back(std::string(value));
            },
            true);
        addValueOption(registry, owner, "--weighted-oit-order-seed", "N",
            "Deterministically permute OIT draws for qualification; 0 preserves production order",
            "--weighted-oit-order-seed requires an unsigned integer",
            [&q](std::string_view value) {
                q.weightedOitOrderSeed = parseUnsigned(value, "--weighted-oit-order-seed");
            });
        addValueOption(registry, owner, "--capture-frame", "INDEX",
            "Capture zero-based measured frame INDEX",
            "--capture-frame requires a measured-frame index",
            [&q](std::string_view value) {
                q.captureFrameIndex = parseUnsigned(value, "--capture-frame");
            });
        addValueOption(registry, owner, "--capture-frames", "FIRST:LAST[:STEP]",
            "Capture measured frames FIRST..LAST (inclusive, every STEP); one "
            "artifact per frame, written as it completes",
            "--capture-frames requires a measured-frame range",
            [&q](std::string_view value) {
                q.captureFrameRange = parseCaptureFrameRange(value);
            });
        addValueOption(registry, owner, "--benchmark-hold-frame", "F",
            "Freeze benchmark camera, motion, cuts and visibility at benchmark "
            "frame F (application frames: warmup counts, measured m = warmup + m)",
            "--benchmark-hold-frame requires a benchmark frame index",
            [&q](std::string_view value) {
                q.benchmarkHoldFrame = parseUnsigned(value, "--benchmark-hold-frame");
            });
        addValueOption(registry, owner, "--benchmark-shutter-samples", "N,SHUTTER",
            "With --benchmark-hold-frame: pose the held frame at N stratified sub-frame "
            "instants across a SHUTTER-frame shutter centred on it, one per frame "
            "(motion-blur ground truth)",
            "--benchmark-shutter-samples requires N,SHUTTER",
            [&q](std::string_view value) {
                const size_t comma = value.find(',');
                if (comma == std::string_view::npos)
                    throw std::invalid_argument("--benchmark-shutter-samples requires N,SHUTTER");
                const uint64_t samples = parseUnsigned(value.substr(0, comma),
                    "--benchmark-shutter-samples");
                double shutter = 0.0;
                const std::string_view text = value.substr(comma + 1);
                const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(),
                    shutter);
                if (samples < 1 || samples > 4096 || error != std::errc{} ||
                    end != text.data() + text.size() || !std::isfinite(shutter) ||
                    shutter < 0.0 || shutter > 4.0)
                    throw std::invalid_argument("--benchmark-shutter-samples requires N in "
                        "[1, 4096] and SHUTTER in [0, 4] frames");
                q.benchmarkShutterSamples = static_cast<uint32_t>(samples);
                q.benchmarkShutterFrames = shutter;
            });
        addValueOption(registry, owner, "--benchmark-aperture-samples", "N",
            "With --benchmark-hold-frame and --qualification-lens: move the camera over N "
            "stratified points of the lens aperture, one per frame, keeping the focus plane "
            "fixed (depth-of-field ground truth)",
            "--benchmark-aperture-samples requires N in [1, 4096]",
            [&q](std::string_view value) {
                const uint64_t samples = parseUnsigned(value, "--benchmark-aperture-samples");
                if (samples < 1 || samples > 4096)
                    throw std::invalid_argument(
                        "--benchmark-aperture-samples requires N in [1, 4096]");
                q.benchmarkApertureSamples = static_cast<uint32_t>(samples);
            });
        addValueOption(registry, owner, "--benchmark-light-samples", "N,SUN_DEGREES",
            "With --benchmark-hold-frame: move every light over N stratified points of its "
            "emitting area, one per frame (a sun over a disc of SUN_DEGREES angular diameter, "
            "local lights inside their source sphere); averaged hard shadows are the "
            "penumbra ground truth",
            "--benchmark-light-samples requires N,SUN_DEGREES",
            [&q](std::string_view value) {
                const size_t comma = value.find(',');
                if (comma == std::string_view::npos)
                    throw std::invalid_argument(
                        "--benchmark-light-samples requires N,SUN_DEGREES");
                const uint64_t samples = parseUnsigned(value.substr(0, comma),
                    "--benchmark-light-samples");
                double degrees = 0.0;
                const std::string_view text = value.substr(comma + 1);
                const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(),
                    degrees);
                if (samples < 1 || samples > 4096 || error != std::errc{} ||
                    end != text.data() + text.size() || !std::isfinite(degrees) ||
                    degrees < 0.0 || degrees > 20.0)
                    throw std::invalid_argument("--benchmark-light-samples requires N in "
                        "[1, 4096] and SUN_DEGREES in [0, 20]");
                q.benchmarkLightSamples = static_cast<uint32_t>(samples);
                q.benchmarkLightSunDiameterDegrees = static_cast<float>(degrees);
            });
        addSwitch(registry, owner, "--capture-accumulate",
            "Average a --capture-frames range of scene-linear captures into one image (accumulation references)",
            [&q] { q.captureAccumulate = true; });
        addValueOption(registry, owner, "--capture-directory", "PATH",
            "Write a stable .tga/.json capture pair under PATH",
            "--capture-directory requires a path",
            [&q](std::string_view value) { q.captureDirectory = std::string(value); },
            true);
        addValueOption(registry, owner, "--capture-point", "NAME",
            "Capture scene (default; before temporal resolve), scene-resolved (after it), final-sdr, or final-output",
            "--capture-point requires scene, scene-resolved, final-sdr, or final-output",
            [&q](std::string_view value) {
                if (value == "scene") {
                    q.capturePoint = FrameCapturePoint::SceneLinear;
                }
                else if (value == "final-sdr") {
                    q.capturePoint = FrameCapturePoint::FinalSdr;
                }
                else if (value == "final-output") {
                    q.capturePoint = FrameCapturePoint::FinalOutput;
                }
                else if (value == "scene-resolved") {
                    q.capturePoint = FrameCapturePoint::SceneResolved;
                }
                else {
                    throw std::invalid_argument(
                        "--capture-point requires scene, scene-resolved, final-sdr, or final-output");
                }
            });
        addValueOption(registry, owner, "--capture-format", "LIST",
            "Capture files, comma-separated: pfm (always written; the hashed image), "
            "jxr (JPEG XR scRGB) and png-pq (16-bit PNG, BT.2100 PQ) HDR screenshots "
            "of final-output HDR captures (M9c)",
            "--capture-format requires a format list",
            [&q](std::string_view value) {
                q.captureImageFormats = parseCaptureFormats(value);
            });
        addSwitch(registry, owner, "--require-capture-signal",
            "Reject constant/nonfinite RGB captures (fixture sanity gate)",
            [&q] { q.requireCaptureSignal = true; });
        addSwitch(registry, owner, "--reference-direct-gbuffer",
            "Qualification: direct GBuffer, conventional-shadow, and probe-capture submission",
            [&q] { q.forceDirectGBufferReference = true; });
        addSwitch(registry, owner, "--reference-direct-shadows",
            "Qualification: conventional directional/spot/point shadows only",
            [&q] { q.forceDirectShadowReference = true; });
        addSwitch(registry, owner, "--reference-direct-probe-capture",
            "Qualification: direct probe capture while other consumers stay automatic",
            [&q] { q.forceDirectProbeCaptureReference = true; });
        addSwitch(registry, owner, "--shadow-indirect-qualification-oracle",
            "Repeat device-built shadow visibility on CPU for exact qualification",
            [&q] { q.shadowIndirectQualificationOracle = true; });
        addSwitch(registry, owner, "--virtual-shadow-depth-qualification-oracle",
            "Expensive full-depth CPU/GPU request comparison",
            [&q, &c] {
                c.experimentalVirtualShadowResources = true;
                q.virtualShadowDepthQualificationOracle = true;
            });
        addSwitch(registry, owner, "--gpu-lod-qualification-oracle",
            "Repeat GPU LOD selection on CPU for exact qualification",
            [&q] { q.gpuLodQualificationOracle = true; });
        addSwitch(registry, owner, "--probe-lod-qualification-oracle",
            "Repeat probe LOD commands on CPU for exact qualification",
            [&q] { q.probeLodQualificationOracle = true; });
        addSwitch(registry, owner, "--depth-occlusion-qualification-oracle",
            "Repeat fused occlusion projection/query independently for exact qualification",
            [&q] { q.depthOcclusionQualificationOracle = true; });
        addSwitch(registry, owner, "--qualification-indirect-stream-digest",
            "Print a digest of every GPU-driven compaction stream per view and frame",
            [&q] { q.indirectStreamDigest = true; });
        addSwitch(registry, owner, "--qualification-caster-revision-oracle",
            "Recompute the retired per-frame caster hashes and compare change frames with the caster revisions",
            [&q] { q.casterRevisionOracle = true; });
        addSwitch(registry, owner, "--qualification-extraction-verifier",
            "Run the full-walk GPU-scene observation beside the change-driven one every frame and fail on any difference",
            [&q] { q.extractionVerifier = true; });
        addSwitch(registry, owner, "--qualification-alias-poison",
            "Fill render-graph alias heaps with NaN at frame start (implies aliasing on)",
            [&q, &c] {
                c.renderGraphAliasing = true;
                q.aliasPoison = true;
            });
        addValueOption(registry, owner, "--qualification-scripted-changes", "PATH",
            "Apply a deterministic mid-run change scenario (hitch measurement)",
            "--qualification-scripted-changes requires a path",
            [&q](std::string_view value) { q.scriptedChanges = std::string(value); },
            true);
        addValueOption(registry, owner, "--qualification-background-cook", "PATH",
            "Starvation test: re-cook this asset (DDC bypassed) in a loop of Background tasks for the whole run",
            "--qualification-background-cook requires a path",
            [&q](std::string_view value) { q.backgroundCookSource = std::string(value); },
            true);
        addSwitch(registry, owner, "--qualification-frame-task-probe",
            "Starvation test: join a fixed frame-critical parallelFor every frame and report its worker start and join times",
            [&q] { q.frameTaskProbe = true; });
        addSwitch(registry, owner, "--qualification-allocation-trace",
            "Record a call stack for every steady-frame allocation (allocation.cpp.*) and report them grouped by stack (implies CPU profiling)",
            [&q, &c] {
                q.allocationTrace = true;
                c.enableCpuProfiling = true;
            });
        addSwitch(registry, owner, "--qualification-probe-finalize-drain",
            "Publish each reflection-probe capture at the frame after it is recorded (waits for the GPU when one is pending)",
            [&q] { q.probeFinalizeDrain = true; });
        addValueOption(registry, owner, "--qualification-physical-camera",
            "FNUMBER,SHUTTER_S,ISO,INFLUENCE",
            "Evidence runs: the free camera uses these true camera settings with physical exposure on (M9c)",
            "--qualification-physical-camera requires four comma-separated numbers",
            [&q](std::string_view value) {
                std::array<float, 4> v{};
                for (size_t index = 0; index < v.size(); ++index) {
                    const size_t comma = value.find(',');
                    if ((comma == std::string_view::npos) != (index + 1 == v.size()))
                        throw std::invalid_argument(
                            "--qualification-physical-camera requires four comma-separated numbers");
                    const std::string_view part = value.substr(0, comma);
                    const auto [end, error] = std::from_chars(part.data(),
                        part.data() + part.size(), v[index]);
                    if (error != std::errc{} || end != part.data() + part.size() ||
                        !std::isfinite(v[index]))
                        throw std::invalid_argument(
                            "--qualification-physical-camera requires four comma-separated numbers");
                    if (comma != std::string_view::npos) value.remove_prefix(comma + 1);
                }
                q.physicalCamera = v;
            });
        addValueOption(registry, owner, "--qualification-lens",
            "FNUMBER,FOCUS_M,BLADES,CURVATURE,ROTATION_DEG",
            "Evidence runs: the free camera uses this lens with its true settings driving depth of field (M9c)",
            "--qualification-lens requires five comma-separated numbers",
            [&q](std::string_view value) {
                constexpr const char* message =
                    "--qualification-lens requires five comma-separated numbers";
                std::array<float, 5> v{};
                for (size_t index = 0; index < v.size(); ++index) {
                    const size_t comma = value.find(',');
                    if ((comma == std::string_view::npos) != (index + 1 == v.size()))
                        throw std::invalid_argument(message);
                    const std::string_view part = value.substr(0, comma);
                    const auto [end, error] = std::from_chars(part.data(),
                        part.data() + part.size(), v[index]);
                    if (error != std::errc{} || end != part.data() + part.size() ||
                        !std::isfinite(v[index]))
                        throw std::invalid_argument(message);
                    if (comma != std::string_view::npos) value.remove_prefix(comma + 1);
                }
                if (v[0] < 0.7f || v[0] > 64.0f || v[1] <= 0.0f || v[2] < 0.0f ||
                    v[2] > 16.0f || v[2] != std::floor(v[2]) || v[3] < 0.0f || v[3] > 1.0f)
                    throw std::invalid_argument("--qualification-lens requires an f-number in "
                        "[0.7, 64], a positive focus distance, 0-16 blades and curvature in [0, 1]");
                q.lens = v;
            });
        addValueOption(registry, owner, "--qualification-vignette", "STRENGTH",
            "Evidence runs: the free camera's true settings drive the natural lens vignette at this strength, 0-1 (M9c)",
            "--qualification-vignette requires a strength in [0, 1]",
            [&q](std::string_view value) {
                float strength = 0.0f;
                const auto [end, error] = std::from_chars(value.data(),
                    value.data() + value.size(), strength);
                if (error != std::errc{} || end != value.data() + value.size() ||
                    !(strength >= 0.0f && strength <= 1.0f))
                    throw std::invalid_argument(
                        "--qualification-vignette requires a strength in [0, 1]");
                q.naturalVignette = strength;
            });
        addValueOption(registry, owner, "--qualification-volume-grade", "PATH",
            "A global post-process volume with this grade (the project file's \"grading\" fields; M9c)",
            "--qualification-volume-grade requires a path",
            [&q](std::string_view value) { q.volumeGradeFile = std::filesystem::path(value); });
        addValueOption(registry, owner, "--qualification-output-screenshot", "FRAME",
            "Evidence runs: the editor's Save Screenshot command at measured frame FRAME (files in out/screenshots/; M9c)",
            "--qualification-output-screenshot requires a frame index",
            [&q](std::string_view value) {
                q.outputScreenshotFrame = parseUnsigned(value,
                    "--qualification-output-screenshot");
            });
        addSwitch(registry, owner, "--qualification-exposure-trace",
            "Read back each frame's adapted exposure and histogram summary (auto-exposure); print IRIDIUM_EXPOSURE lines",
            [&q] { q.exposureTrace = true; });
        addValueOption(registry, owner, "--qualification-simulate-device-lost-report", "N",
            "Write a device-loss report (IRIDIUM_DEVICE_LOST) for a fabricated VK_ERROR_DEVICE_LOST at backend frame N; the device is not lost and the run continues",
            "--qualification-simulate-device-lost-report requires a frame index",
            [&q](std::string_view value) {
                q.simulateDeviceLostReportFrame = parseUnsigned(value,
                    "--qualification-simulate-device-lost-report");
            });
        addSwitch(registry, owner, "--validate-depth-pyramid-capture",
            "Read back live depth and verify every pyramid mip",
            [&q, &c] {
                c.experimentalDepthPyramid = true;
                q.validateDepthPyramidCapture = true;
            });
        addSwitch(registry, owner, "--validate-depth-pyramid-resize",
            "Exercise deterministic scene-target resize/history recovery",
            [&q, &c] {
                c.experimentalDepthPyramid = true;
                q.validateDepthPyramidResize = true;
            });
        addValueOption(registry, owner, "--gpu-lod-minimum-resident-level", "N",
            "Qualification: physically withhold finer LOD index ranges (0..15)",
            "--gpu-lod-minimum-resident-level requires 0..15",
            [&q](std::string_view value) {
                const uint64_t level = parseUnsigned(value, "--gpu-lod-minimum-resident-level");
                if (level > 15u) {
                    throw std::invalid_argument(
                        "--gpu-lod-minimum-resident-level requires 0..15");
                }
                q.gpuLodMinimumResidentLevel = static_cast<uint32_t>(level);
            });
        addSwitch(registry, owner, "--progressive-publication",
            "Stream texture mip levels after a model's first publication",
            [&q] { q.progressivePublication = true; });
        addValueOption(registry, owner, "--texture-stream-budget-mib", "N",
            "Texture level streaming bytes per frame (MiB, >= 1)",
            "--texture-stream-budget-mib requires a positive integer",
            [&q](std::string_view value) {
                q.textureStreamBudgetMib =
                    parseUnsigned(value, "--texture-stream-budget-mib");
                if (q.textureStreamBudgetMib == 0u ||
                    q.textureStreamBudgetMib > 65536u) {
                    throw std::invalid_argument(
                        "--texture-stream-budget-mib requires 1..65536");
                }
            });
        addValueOption(registry, owner, "--texture-stream-budget-us", "N",
            "Texture level streaming CPU time per frame (microseconds)",
            "--texture-stream-budget-us requires a positive integer",
            [&q](std::string_view value) {
                q.textureStreamBudgetMicroseconds =
                    parseUnsigned(value, "--texture-stream-budget-us");
                if (q.textureStreamBudgetMicroseconds == 0u) {
                    throw std::invalid_argument(
                        "--texture-stream-budget-us requires a positive integer");
                }
            });

        const std::string ownerName(owner);
        registry.addValidator(ownerName, [&q] {
            if (q.captureFrameIndex && q.captureFrameRange) {
                throw std::invalid_argument(
                    "--capture-frame and --capture-frames are mutually exclusive");
            }
            if (q.captureFrameRange && q.captureDirectory.empty()) {
                throw std::invalid_argument(
                    "--capture-frames and --capture-directory must be specified together");
            }
            if (capturesFrames(q) != !q.captureDirectory.empty()) {
                throw std::invalid_argument(
                    "--capture-frame and --capture-directory must be specified together");
            }
        }, AppCli::kValidateCapturePairing);
        registry.addValidator(ownerName, [&q] {
            if (q.requireCaptureSignal && !capturesFrames(q)) {
                throw std::invalid_argument(
                    "--require-capture-signal requires a capture request");
            }
        }, AppCli::kValidateCaptureSignal);
        registry.addValidator(ownerName, [&q, &c] {
            if (q.capturePoint == FrameCapturePoint::FinalSdr &&
                c.outputTransport != Color::OutputTransport::SdrSrgb) {
                throw std::invalid_argument(
                    "--capture-point final-sdr requires --output-transport sdr");
            }
        }, AppCli::kValidateFinalSdrCapture);
        // M9c C2: HDR screenshot files need an HDR final-output capture. A run
        // whose transport resolves to SDR at run time (auto, or HDR
        // unavailable) records each requested file as skipped in the sidecar.
        registry.addValidator(ownerName, [&q, &c] {
            const bool hdrFiles = std::ranges::any_of(q.captureImageFormats,
                [](CaptureImageFormat format) { return format != CaptureImageFormat::Pfm; });
            if (!hdrFiles) return;
            if (!capturesFrames(q) || q.capturePoint != FrameCapturePoint::FinalOutput ||
                c.outputTransport == Color::OutputTransport::SdrSrgb) {
                throw std::invalid_argument(kCaptureFormatHdrMessage);
            }
            if (std::ranges::find(q.captureImageFormats, CaptureImageFormat::JpegXrScRgb) !=
                    q.captureImageFormats.end() && !jpegXrSupported()) {
                throw std::invalid_argument(
                    "--capture-format jxr requires Windows (Windows Imaging Component)");
            }
        }, AppCli::kValidateFinalSdrCapture + 5);
        registry.addValidator(ownerName, [&q] {
            if (q.validateLightTableScale != 0 && q.clusterStressLightCount != 0) {
                throw std::invalid_argument(
                    "Light-table and cluster-stress generators are mutually exclusive");
            }
        }, AppCli::kValidateLightGenerators);
        // After every frozen-order check: the per-frame drain timeline is
        // appended to the CPU profile.
        registry.addValidator(ownerName, [&q] {
            if (!q.scriptedChanges.empty() && q.cpuProfileOutput.empty()) {
                throw std::invalid_argument(
                    "--qualification-scripted-changes requires --profile-cpu-output");
            }
        }, AppCli::kValidateLightGenerators + 10);
        registry.addValidator(ownerName, [&q] {
            if (q.benchmarkHoldFrame && q.benchmarkId.empty()) {
                throw std::invalid_argument(
                    "--benchmark-hold-frame requires --benchmark");
            }
            if (q.benchmarkShutterSamples != 0 && !q.benchmarkHoldFrame) {   // M9c C7
                throw std::invalid_argument(
                    "--benchmark-shutter-samples requires --benchmark-hold-frame");
            }
            if (q.benchmarkApertureSamples != 0 && (!q.benchmarkHoldFrame || !q.lens)) {
                throw std::invalid_argument("--benchmark-aperture-samples requires "
                    "--benchmark-hold-frame and --qualification-lens");   // M9c C8
            }
            if (q.benchmarkLightSamples != 0 && !q.benchmarkHoldFrame) {   // M7.8
                throw std::invalid_argument(
                    "--benchmark-light-samples requires --benchmark-hold-frame");
            }
            if (q.captureAccumulate && !q.captureFrameRange) {   // M9c C8
                throw std::invalid_argument("--capture-accumulate requires --capture-frames");
            }
            if (!q.benchmarkModelArtifacts.empty() && q.benchmarkId.empty()) {
                throw std::invalid_argument(
                    "--benchmark-model-artifact requires --benchmark");
            }
        }, AppCli::kValidateLightGenerators + 20);
    }

} // namespace Iridium
