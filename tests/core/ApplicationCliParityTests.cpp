// M7R R2.4 contract for the registry-driven IridiumEngine command line.
//
// 1. A per-flag table, written from the original 6b000ad else-if parser (the
//    spec): every flag is accepted with a valid value and changes exactly the
//    expected fields (including implied flags); missing and invalid values fail
//    with the exact original messages; each flag has the expected owner.
// 2. Aliases and removed flags.
// 3. Usage text groups and layout.
// 4. Without the qualification registrations the qualification flags are
//    unknown options.
//
// During R2 a frozen copy of the 6b000ad parser and a 15,821-vector parity
// corpus proved the refactor exact; they were retired at M7R R2.10 (plan log).
// Since R2.9 the parse result is ApplicationConfig plus the qualification
// library's QualificationOptions (CombinedConfig).

#include "app/DisplayCalibrationFile.h"
#include "app/ProjectSettingsFile.h"
#include "app/ApplicationConfig.h"
#include "app/cli/ApplicationCliOptions.h"
#include "qualification/QualificationOptions.h"
#include "core/cli/CliOptionRegistry.h"

#include <charconv>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Iridium;
    using Args = std::vector<std::string_view>;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    #define CHECK_MSG(condition, message) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << "): " \
                          << message << '\n'; \
                return false; \
            } \
        } while (false)

    template <typename T>
    std::string exact(T value) {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        return std::string(buffer, result.ptr);
    }

    template <typename E>
    int enumValue(E value) {
        return static_cast<int>(value);
    }

    // The registry parser writes two structs since M7R R2.9 (no field overlap).
    struct CombinedConfig : ApplicationConfig, QualificationOptions {};

    // Every field, exactly (floats round-trip via to_chars). Instantiated for
    // CombinedConfig.
    template <typename Config>
    std::string describe(const Config& c) {
        std::ostringstream s;
        const auto field = [&s](const char* name, const std::string& value) {
            s << name << '=' << value << ';';
        };
        const auto flag = [&](const char* name, bool value) { field(name, value ? "1" : "0"); };
        flag("enableValidation", c.enableValidation);
        flag("enableSynchronizationValidation", c.enableSynchronizationValidation);
        flag("enableCpuProfiling", c.enableCpuProfiling);
        flag("enableGpuProfiling", c.enableGpuProfiling);
        flag("enableTransparentPipelineStatistics", c.enableTransparentPipelineStatistics);
        field("gBufferLayout", exact(enumValue(c.gBufferLayout)));
        field("opaquePath", exact(enumValue(c.opaquePath)));
        field("geometryPath", exact(enumValue(c.geometryPath)));
        flag("meshShaders", c.meshShaders);
        field("geometryFreezeCullingFrame", std::to_string(c.geometryFreezeCullingFrame));
        field("geometryErrorPixels", exact(c.geometryErrorPixels));
        field("geometryDebug", exact(enumValue(c.geometryDebug)));
        flag("geometryOcclusion", c.geometryOcclusion);
        flag("geometryTraversal", c.geometryTraversal);
        field("geometryPageBudgetMiB", exact(c.geometryPageBudgetMiB));
        flag("geometryShadowCasters", c.geometryShadowCasters);
        flag("geometryShadowOneSided", c.geometryShadowOneSided);
        field("geometryShadowErrorTexels", exact(c.geometryShadowErrorTexels));
        field("geometrySoftwareRaster", c.geometrySoftwareRaster ? "true" : "false");
        field("geometryShadowSoftwareRaster",
            c.geometryShadowSoftwareRaster ? "true" : "false");
        flag("indexedOcclusion", c.indexedOcclusion);
        field("geometrySoftwareTrianglePixels", exact(c.geometrySoftwareTrianglePixels));
        flag("showHelp", c.showHelp);
        flag("windowVisible", c.windowVisible);
        flag("windowDecorated", c.windowDecorated);
        flag("showProfiler", c.showProfiler);
        flag("showMaterialDiagnostics", c.showMaterialDiagnostics);
        flag("selectBenchmarkEntity", c.selectBenchmarkEntity);
        flag("disableBenchmarkLocalShadows", c.disableBenchmarkLocalShadows);
        flag("forceDirectGBufferReference", c.forceDirectGBufferReference);
        flag("forceDirectShadowReference", c.forceDirectShadowReference);
        flag("forceDirectProbeCaptureReference", c.forceDirectProbeCaptureReference);
        flag("shadowIndirectQualificationOracle", c.shadowIndirectQualificationOracle);
        field("experimentalShadowLodErrorTexels", exact(c.experimentalShadowLodErrorTexels));
        field("shadowLodMaximumLevel", exact(c.shadowLodMaximumLevel));
        field("experimentalGpuLodErrorPixels", exact(c.experimentalGpuLodErrorPixels));
        field("gpuLodMaximumLevel", exact(c.gpuLodMaximumLevel));
        field("gpuLodHysteresisFraction", exact(c.gpuLodHysteresisFraction));
        flag("gpuLodQualificationOracle", c.gpuLodQualificationOracle);
        field("experimentalProbeLodErrorPixels", exact(c.experimentalProbeLodErrorPixels));
        field("probeLodMaximumLevel", exact(c.probeLodMaximumLevel));
        flag("probeLodQualificationOracle", c.probeLodQualificationOracle);
        flag("experimentalDepthPyramid", c.experimentalDepthPyramid);
        flag("experimentalDepthOcclusionQuery", c.experimentalDepthOcclusionQuery);
        flag("experimentalDepthOcclusionRejection", c.experimentalDepthOcclusionRejection);
        flag("depthOcclusionQualificationOracle", c.depthOcclusionQualificationOracle);
        flag("indirectStreamDigest", c.indirectStreamDigest);
        flag("casterRevisionOracle", c.casterRevisionOracle);
        flag("extractionVerifier", c.extractionVerifier);
        flag("renderGraphAliasing", c.renderGraphAliasing);
        field("temporalJitter", c.temporalJitter ? (*c.temporalJitter ? "on" : "off") : "auto");
        field("antiAliasing", exact(enumValue(c.antiAliasing)));
        field("taaTuning", c.taaTuning ? std::to_string(c.taaTuning->minimumHistoryWeight) + "/" +
            std::to_string(c.taaTuning->maximumHistoryWeight) + "/" +
            std::to_string(c.taaTuning->motionPixelsForMinimum) + "/" +
            std::to_string(c.taaTuning->varianceGamma) + "/" +
            std::to_string(c.taaTuning->reconstructionSharpness) + "/" +
            std::to_string(c.taaTuning->staticVarianceGamma) + "/" +
            std::to_string(c.taaTuning->stillHistoryWeight) : std::string("default"));
        field("temporalJitterSequenceLength", std::to_string(c.temporalJitterSequenceLength));
        field("exposureMode", exact(enumValue(c.exposureMode)));
        field("autoExposureSettings", c.autoExposureSettings
            ? std::to_string(c.autoExposureSettings->histogramMinEv100) + "/" +
                std::to_string(c.autoExposureSettings->histogramMaxEv100) + "/" +
                std::to_string(c.autoExposureSettings->lowPercentile) + "/" +
                std::to_string(c.autoExposureSettings->highPercentile) + "/" +
                std::to_string(c.autoExposureSettings->minimumEv100) + "/" +
                std::to_string(c.autoExposureSettings->maximumEv100) + "/" +
                std::to_string(c.autoExposureSettings->speedUpEvPerSecond) + "/" +
                std::to_string(c.autoExposureSettings->speedDownEvPerSecond) + "/" +
                std::to_string(c.autoExposureSettings->centreWeight) + "/" +
                std::to_string(c.autoExposureSettings->perceivedBrightness)
            : std::string("default"));
        flag("bloom.enabled", c.bloom.enabled);
        field("motionBlur", std::string(c.motionBlur.enabled ? "on/" : "off/") +   // M9c C7
            exact(c.motionBlur.strength) + "/" + exact(c.motionBlur.shutterAngleDegrees) + "/" +
            exact(c.motionBlur.maxRadiusPixels) + "/" + exact(c.motionBlur.samples) +
            (c.motionBlur.beforeTemporalAa ? "/before-taa" : "/after-taa") +
            (c.motionBlur.quality == MotionBlurQuality::Optimized ? "/optimized" : "/full"));
        field("depthOfField", std::string(c.depthOfField.enabled ? "on/" : "off/") +   // M9c C8
            exact(c.depthOfField.strength) + "/" + exact(c.depthOfField.maxRadiusPixels) + "/" +
            exact(c.depthOfField.rings) +
            (c.depthOfField.beforeTemporalAa ? "/before-taa" : "/after-taa") +
            (c.depthOfField.quality == DepthOfFieldQuality::Optimized ? "/optimized" : "/full"));
        field("lensEffects", std::string(c.lensEffects.vignette ? "v:" : "-:") +   // M9c C9
            exact(c.lensEffects.vignetteIntensity) + "/" + exact(c.lensEffects.vignetteFalloff) +
            "/" + exact(c.lensEffects.vignetteRoundness) +
            (c.lensEffects.chromaticAberration ? " ca:" : " -:") +
            exact(c.lensEffects.chromaticAberrationStrength) + "/" +
            exact(c.lensEffects.chromaticAberrationSamples) +
            (c.lensEffects.filmGrain ? " g:" : " -:") + exact(c.lensEffects.grainIntensity) +
            "/" + exact(c.lensEffects.grainSize) + "/" + exact(c.lensEffects.grainColour) + "/" +
            exact(c.lensEffects.grainResponse) + (c.lensEffects.flare ? " f:" : " -:") +
            exact(c.lensEffects.flareIntensity) + "/" + exact(c.lensEffects.flareThreshold) + "/" +
            exact(c.lensEffects.flareGhosts) + "/" +
            exact(c.lensEffects.flareGhostSize) + "/" + exact(c.lensEffects.flareStarburst) + "/" +
            exact(c.lensEffects.flareStarburstLength) + "/" + exact(c.lensEffects.flareBlades) +
            "/" + exact(c.lensEffects.flareBladeRotationDegrees));
        field("bloom.settings", exact(c.bloom.intensity) + "/" + exact(c.bloom.threshold) +
            "/" + exact(c.bloom.knee) + "/" + exact(c.bloom.levels) + "/" +
            exact(static_cast<int>(c.bloom.karis)));
        field("textureAnisotropy", exact(c.textureAnisotropy));
        field("uploadQueue", exact(enumValue(c.uploadQueue)));
        flag("gpuCrashCheckpoints", c.gpuCrashCheckpoints);
        flag("aliasPoison", c.aliasPoison);
        flag("validateDepthPyramidCapture", c.validateDepthPyramidCapture);
        flag("validateDepthPyramidResize", c.validateDepthPyramidResize);
        field("gpuLodMinimumResidentLevel", exact(c.gpuLodMinimumResidentLevel));
        flag("progressivePublication", c.progressivePublication);
        field("textureStreamBudgetMib", exact(c.textureStreamBudgetMib));
        field("textureStreamBudgetMicroseconds", exact(c.textureStreamBudgetMicroseconds));
        flag("forceWireframe", c.forceWireframe);
        flag("validateTextureResidencyChurn", c.validateTextureResidencyChurn);
        flag("validateReflectionProbes", c.validateReflectionProbes);
        flag("validateOrdinary2Capture", c.validateOrdinary2Capture);
        flag("validateOrdinary2Fallback", c.validateOrdinary2Fallback);
        flag("validateOrdinary2Resize", c.validateOrdinary2Resize);
        flag("validateWeightedOitResize", c.validateWeightedOitResize);
        flag("validateDeepLayeredCapture", c.validateDeepLayeredCapture);
        flag("validateDeepLayeredLifecycle", c.validateDeepLayeredLifecycle);
        flag("validateOutputTransportSwitch", c.validateOutputTransportSwitch);
        field("deepLayeredCaptureQuality", exact(enumValue(c.deepLayeredCaptureQuality)));
        field("validateTextureTableScale", exact(c.validateTextureTableScale));
        field("validateMaterialTableScale", exact(c.validateMaterialTableScale));
        field("validateLightTableScale", exact(c.validateLightTableScale));
        field("clusterStressLightCount", exact(c.clusterStressLightCount));
        field("clusterTileSize", exact(c.clusterTileSize));
        field("clusterDepthSlices", exact(c.clusterDepthSlices));
        const ProjectShadowSettings& sh = c.shadowSettings;
        field("shadow.filterMode", exact(enumValue(sh.filterMode)));
        field("shadow.qualityProfile", exact(enumValue(sh.qualityProfile)));
        field("shadow.sourceDiameter", exact(sh.directionalSourceAngularDiameterDegrees));
        field("shadow.maximumPenumbraTexels", exact(sh.maximumPenumbraTexels));
        field("shadow.directionalResolution", exact(sh.directionalResolution));
        field("shadow.maximumDirectionalLights", exact(sh.maximumDirectionalLights));
        field("shadow.maximumCascadeUpdatesPerLight", exact(sh.maximumCascadeUpdatesPerLight));
        field("shadow.directionalMaximumDistanceMeters", exact(sh.directionalMaximumDistanceMeters));
        field("shadow.directionalSplitLambda", exact(sh.directionalSplitLambda));
        field("shadow.directionalGuardBandFraction", exact(sh.directionalGuardBandFraction));
        field("shadow.directionalDepthPaddingMeters", exact(sh.directionalDepthPaddingMeters));
        field("shadow.receiverDepthBias", exact(sh.directionalReceiverDepthBiasTexels));
        field("shadow.receiverPlaneClamp", exact(sh.directionalReceiverPlaneClampTexels));
        field("shadow.normalOffset", exact(sh.directionalNormalOffsetTexels));
        field("shadow.spotAtlasResolution", exact(sh.spotAtlasResolution));
        field("shadow.virtual.representation",
            exact(static_cast<uint32_t>(sh.virtualMaps.representation)));
        field("shadow.virtual.poolPages", exact(sh.virtualMaps.poolPages));
        field("shadow.virtual.resolutionBias", exact(sh.virtualMaps.resolutionBias));
        field("shadow.virtual.rasterPagesPerFrame", exact(sh.virtualMaps.rasterPagesPerFrame));
        field("shadow.virtual.casterTrianglesPerFrame",
            exact(sh.virtualMaps.casterTrianglesPerFrame));
        field("shadow.maximumSpotRenderedTexelsPerFrame", exact(sh.maximumSpotRenderedTexelsPerFrame));
        field("shadow.maximumCompatibleSpotStaleFrames", exact(sh.maximumCompatibleSpotStaleFrames));
        field("shadow.pointPool256Capacity", exact(sh.pointPool256Capacity));
        field("shadow.pointPool512Capacity", exact(sh.pointPool512Capacity));
        field("shadow.pointPool1024Capacity", exact(sh.pointPool1024Capacity));
        field("shadow.maximumPointRenderedTexelsPerFrame", exact(sh.maximumPointRenderedTexelsPerFrame));
        field("shadow.maximumCompatiblePointStaleFrames", exact(sh.maximumCompatiblePointStaleFrames));
        const ProjectReflectionProbeSettings& rp = c.reflectionProbeSettings;
        field("probe.maximumRenderedTexelsPerFrame", exact(rp.maximumRenderedTexelsPerFrame));
        field("probe.maximumFacesPerProbePerFrame", exact(rp.maximumFacesPerProbePerFrame));
        field("probe.maximumCapturesInFlight", exact(rp.maximumCapturesInFlight));
        field("probe.minimumRealtimeFramesBetweenCaptures", exact(rp.minimumRealtimeFramesBetweenCaptures));
        field("probe.prefilterSampleCount", exact(rp.prefilterSampleCount));
        field("manualExposureEv", exact(c.manualExposureEv));
        field("outputOperator", exact(enumValue(c.outputOperator)));
        field("outputLutMode", exact(enumValue(c.outputLutMode)));
        field("peakSource", exact(enumValue(c.peakSource)));
        flag("aces2AcademyExactGamutEdge", c.aces2AcademyExactGamutEdge);
        flag("volumeGradeFold", c.volumeGradeFold);   // M9c C5e
        flag("outputDither.enabled", c.outputDither.enabled);   // M9c C6
        field("outputDither.strength", exact(c.outputDither.strength));
        field("neutral.referenceWhiteNits", exact(c.neutral.referenceWhiteNits));
        field("neutral.gamutCompressionStart", exact(c.neutral.gamutCompressionStart));
        field("neutral.gamutCompressionFocus", exact(c.neutral.gamutCompressionFocus));
        field("displayAdaptation.minimumNits", exact(c.displayAdaptation.minimumNits));   // M9d D2
        field("colorObserver", exact(enumValue(c.colorObserver)));
        flag("thinFilm", c.thinFilm);
        field("thinFilmStrength", exact(c.thinFilmStrength));
        flag("thinFilmLegacyCosine", c.thinFilmLegacyCosine);
        flag("dispersion", c.dispersion);
        field("dispersionStrength", exact(c.dispersionStrength));
        field("dispersionSamples", exact(c.dispersionSamples));
        field("dispersionStaticSamples", exact(c.dispersionStaticSamples));
        field("emissiveBalance", exact(c.emissiveBalance));
        field("displayAdaptation.surround", exact(enumValue(c.displayAdaptation.surround)));
        field("displayAdaptation.surroundStrength",
            exact(c.displayAdaptation.surroundStrength));
        field("displayAdaptation.surroundModel",
            exact(enumValue(c.displayAdaptation.surroundModel)));
        field("displayFullFrameNits", exact(c.displayFullFrameNits));   // M9d D2b
        {
            const DisplayCalibrationPattern& p = c.displayTestPattern;   // M9d D2c
            flag("displayTestPattern.active", p.active);
            field("displayTestPattern.levels", exact(p.backgroundNits) + "/" +
                exact(p.patchNits) + "/" + exact(p.symbolNits) + "/" +
                exact(p.patchAreaFraction));
        }
        field("displayProfile", c.displayProfile);
        field("displayCalibrationFile", c.displayCalibrationFile.generic_string());
        field("displayCalibration.displays", exact(c.displayCalibration.displays.size()));
        {
            const DisplayCommandLine& d = c.displayCommandLine;
            flag("displayCommandLine.peak", d.peak);
            flag("displayCommandLine.referenceWhite", d.referenceWhite);
            flag("displayCommandLine.black", d.black);
            flag("displayCommandLine.fullFrame", d.fullFrame);
            flag("displayCommandLine.surround", d.surround);
            flag("displayCommandLine.surroundStrength", d.surroundStrength);
            flag("displayCommandLine.surroundModel", d.surroundModel);
        }
        {
            const Color::ColorGrade& g = c.grade;   // M9c C5
            field("grade.white", exact(g.temperatureKelvin) + "/" + exact(g.tint));
            field("grade.contrast", exact(g.contrast) + "/" + exact(g.saturation));
            for (const auto& [label, v] : { std::pair{ "grade.slope", g.slope },
                     std::pair{ "grade.offset", g.offset }, std::pair{ "grade.power", g.power },
                     std::pair{ "grade.lift", g.lift }, std::pair{ "grade.gamma", g.gamma },
                     std::pair{ "grade.gain", g.gain } })
                field(label, exact(v.x) + "/" + exact(v.y) + "/" + exact(v.z));
        }
        field("outputTransport", exact(enumValue(c.outputTransport)));
        field("paperWhiteNits", exact(c.paperWhiteNits));
        field("peakNits", exact(c.peakNits));
        field("windowWidth", exact(c.windowWidth));
        field("windowMonitor", c.windowMonitor);
        field("windowHeight", exact(c.windowHeight));
        field("warmupFrameCount", exact(c.warmupFrameCount));
        field("frameLimit", exact(c.frameLimit));
        flag("warmupFrameCountSpecified", c.warmupFrameCountSpecified);
        flag("frameLimitSpecified", c.frameLimitSpecified);
        field("cpuProfileOutput", c.cpuProfileOutput.generic_string());
        field("debugView", exact(enumValue(c.debugView)));
        field("benchmarkId", c.benchmarkId);
        field("benchmarkManifest", c.benchmarkManifest.generic_string());
        field("weightedOitOrderSeed", exact(c.weightedOitOrderSeed));
        field("pipelineCacheDirectory", c.pipelineCacheDirectory.generic_string());
        flag("pipelineCacheEnabled", c.pipelineCacheEnabled);
        field("cookedModelArtifact", c.cookedModelArtifact.generic_string());
        field("cookedEnvironmentArtifact", c.cookedEnvironmentArtifact.generic_string());
        field("editorAssetViewerGuid", c.editorAssetViewerGuid
            ? c.editorAssetViewerGuid->toString() : std::string("none"));
        field("captureFrameIndex", c.captureFrameIndex
            ? exact(*c.captureFrameIndex) : std::string("none"));
        field("captureFrameRange", c.captureFrameRange
            ? exact(c.captureFrameRange->first) + ":" +
                exact(c.captureFrameRange->last) + ":" +
                exact(c.captureFrameRange->step)
            : std::string("none"));
        field("benchmarkHoldFrame", c.benchmarkHoldFrame
            ? exact(*c.benchmarkHoldFrame) : std::string("none"));
        field("benchmarkShutter", exact(c.benchmarkShutterSamples) + "/" +   // M9c C7
            exact(c.benchmarkShutterFrames));
        field("benchmarkAperture", exact(c.benchmarkApertureSamples));   // M9c C8
        flag("captureAccumulate", c.captureAccumulate);
        {
            std::string artifacts;
            for (const std::filesystem::path& artifact : c.benchmarkModelArtifacts)
                artifacts += artifact.generic_string() + ";";
            field("benchmarkModelArtifacts", artifacts);
        }
        flag("requireCaptureSignal", c.requireCaptureSignal);
        field("capturePoint", exact(enumValue(c.capturePoint)));
        {
            std::string formats;
            for (const CaptureImageFormat format : c.captureImageFormats)
                formats += std::string(captureImageFormatName(format)) + ";";
            field("captureImageFormats", formats);
        }
        field("captureDirectory", c.captureDirectory.generic_string());
        field("cacheState", c.cacheState);
        field("scriptedChanges", c.scriptedChanges.generic_string());
        field("backgroundCookSource", c.backgroundCookSource.generic_string());
        flag("frameTaskProbe", c.frameTaskProbe);
        flag("allocationTrace", c.allocationTrace);
        flag("probeFinalizeDrain", c.probeFinalizeDrain);
        flag("exposureTrace", c.exposureTrace);
        field("physicalCamera", c.physicalCamera
            ? exact((*c.physicalCamera)[0]) + "," + exact((*c.physicalCamera)[1]) + "," +
                exact((*c.physicalCamera)[2]) + "," + exact((*c.physicalCamera)[3])
            : std::string("none"));
        field("lens", c.lens   // M9c C8
            ? exact((*c.lens)[0]) + "," + exact((*c.lens)[1]) + "," + exact((*c.lens)[2]) +
                "," + exact((*c.lens)[3]) + "," + exact((*c.lens)[4])
            : std::string("none"));
        field("outputScreenshotFrame", c.outputScreenshotFrame
            ? exact(*c.outputScreenshotFrame) : std::string("none"));
        field("volumeGradeFile", c.volumeGradeFile
            ? c.volumeGradeFile->generic_string() : std::string("none"));
        field("naturalVignette", c.naturalVignette ? exact(*c.naturalVignette) : std::string("none"));
        field("simulateDeviceLostReportFrame", c.simulateDeviceLostReportFrame
            ? exact(*c.simulateDeviceLostReportFrame) : std::string("none"));
        return s.str();
    }

    // The IridiumEngine command line of a qualification build: the runtime,
    // editor and renderer registrations (ApplicationConfig) followed by the
    // qualification library's (QualificationOptions), as main.cpp builds it.
    void registerEngineOptions(Cli::CliOptionRegistry& registry, CombinedConfig& c) {
        AppCli::registerApplicationOptions(registry, c);
        registerQualificationOptions(registry, c, c);
    }

    CombinedConfig parseEngineConfig(std::span<const std::string_view> arguments) {
        CombinedConfig config{};
        Cli::CliOptionRegistry registry;
        registerEngineOptions(registry, config);
        registry.parse(arguments);
        return config;
    }

    std::string engineUsage() {
        CombinedConfig unused{};
        Cli::CliOptionRegistry registry;
        registerEngineOptions(registry, unused);
        return applicationUsage(registry);
    }

    // "OK:<config>" or "ERR:<kind>:<message>".
    template <typename Parser>
    std::string outcome(Parser parser, const Args& args) {
        try {
            return "OK:" + describe(parser(args));
        }
        catch (const std::invalid_argument& error) {
            return std::string("ERR:invalid_argument:") + error.what();
        }
        catch (const std::exception& error) {
            return std::string("ERR:exception:") + error.what();
        }
    }

    std::string newOutcome(const Args& args) { return outcome(&parseEngineConfig, args); }
    std::string error(std::string_view message) {
        return "ERR:invalid_argument:" + std::string(message);
    }

    std::string joined(const Args& args) {
        std::string text;
        for (const std::string_view arg : args) {
            text += '[';
            text += arg;
            text += ']';
        }
        return text;
    }

    constexpr std::string_view kGuid = "019fb73d-5a26-7326-8688-ea55a972179c";
    constexpr std::string_view kNilGuid = "00000000-0000-0000-0000-000000000000";

    struct InvalidValue {
        std::string_view value;
        std::string_view message;
    };

    struct FlagCase {
        std::string_view name;
        std::string_view owner;
        // Empty for a switch.
        std::string_view validValue;
        // Extra arguments the post-parse checks need for an accepted run.
        Args context;
        // Mutates a default config into the expected result of name+value+context.
        std::function<void(CombinedConfig&)> expect;
        std::string_view missingMessage;  // empty for a switch
        std::vector<InvalidValue> invalid;
    };

    constexpr std::string_view kCaptureFramesMessage =
        "--capture-frames requires FIRST:LAST[:STEP] measured-frame indices "
        "with FIRST <= LAST and STEP >= 1";

    constexpr std::string_view kCaptureFormatMessage =
        "--capture-format requires a comma-separated list of pfm, jxr, png-pq";
    constexpr std::string_view kCaptureFormatHdrMessage =
        "--capture-format jxr and png-pq require a capture request with "
        "--capture-point final-output and --output-transport scrgb, hdr10, or auto";

    constexpr std::string_view R = "runtime";
    constexpr std::string_view E = "editor";
    constexpr std::string_view G = "renderer";
    constexpr std::string_view Q = "qualification";

    // The spec: one row per flag of the 6b000ad parser (82 flags; the removed
    // --developer-legacy-transparency is checked separately).
    std::vector<FlagCase> flagTable() {
        using C = CombinedConfig;
        const Args captureContext{ "--capture-frame", "0", "--capture-directory", "out/cap" };
        const auto withCapture = [](C& c) {
            c.captureFrameIndex = 0;
            c.captureDirectory = "out/cap";
        };
        return {
            // --- runtime (13) ---
            { "--validation", R, {}, {}, [](C& c) { c.enableValidation = true; }, {}, {} },
            { "--no-validation", R, {}, {}, [](C& c) { c.enableValidation = false; }, {}, {} },
            { "--validation-sync", R, {}, {}, [](C& c) {
                c.enableValidation = true; c.enableSynchronizationValidation = true; }, {}, {} },
            { "--profile-cpu", R, {}, {}, [](C& c) { c.enableCpuProfiling = true; }, {}, {} },
            { "--profile-gpu", R, {}, {}, [](C& c) {
                c.enableCpuProfiling = true; c.enableGpuProfiling = true; }, {}, {} },
            { "--profile-transparent-overdraw", R, {}, {}, [](C& c) {
                c.enableCpuProfiling = true; c.enableTransparentPipelineStatistics = true; },
                {}, {} },
            { "--hidden-window", R, {}, {}, [](C& c) {
                c.windowVisible = false; c.windowDecorated = false; }, {}, {} },
            { "--borderless-window", R, {}, {}, [](C& c) { c.windowDecorated = false; }, {}, {} },
            { "--cooked-model-artifact", R, "out/ddc/model.irartifact", {}, [](C& c) {
                c.cookedModelArtifact = "out/ddc/model.irartifact"; },
                "--cooked-model-artifact requires a path",
                { { "", "--cooked-model-artifact requires a path" } } },
            { "--cooked-environment-artifact", R, "out/ddc/env.irartifact", {}, [](C& c) {
                c.cookedEnvironmentArtifact = "out/ddc/env.irartifact"; },
                "--cooked-environment-artifact requires a path",
                { { "", "--cooked-environment-artifact requires a path" } } },
            { "--warmup-frames", R, "5", {}, [](C& c) {
                c.warmupFrameCount = 5; c.warmupFrameCountSpecified = true; },
                "--warmup-frames requires a frame count",
                { { "-5", "--warmup-frames requires an unsigned integer" },
                  { "", "--warmup-frames requires an unsigned integer" } } },
            { "--frame-limit", R, "100", {}, [](C& c) {
                c.frameLimit = 100; c.frameLimitSpecified = true; },
                "--frame-limit requires a frame count",
                { { "x", "--frame-limit requires an unsigned integer" },
                  { "1.5", "--frame-limit requires an unsigned integer" } } },
            { "--window-monitor", R, "Kamvas", {}, [](C& c) { c.windowMonitor = "Kamvas"; },
                "--window-monitor requires a monitor index or name", {} },
            { "--window-size", R, "3840x2160", {}, [](C& c) {
                c.windowWidth = 3840; c.windowHeight = 2160; },
                "--window-size requires WIDTHxHEIGHT",
                { { "3840", "--window-size requires WIDTHxHEIGHT" },
                  { "0x2160", "--window-size dimensions are out of range" },
                  { "4000000000x1", "--window-size dimensions are out of range" },
                  { "ax2", "--window-size requires an unsigned integer" } } },
            { "--help", R, {}, {}, [](C& c) { c.showHelp = true; }, {}, {} },
            // --- editor (4) ---
            { "--show-profiler", E, {}, {}, [](C& c) { c.showProfiler = true; }, {}, {} },
            { "--show-material-diagnostics", E, {}, {}, [](C& c) {
                c.showMaterialDiagnostics = true; }, {}, {} },
            { "--wireframe", E, {}, {}, [](C& c) { c.forceWireframe = true; }, {}, {} },
            { "--open-asset-viewer", E, kGuid, {}, [](C& c) {
                c.editorAssetViewerGuid = AssetGuid::parse(kGuid); },
                "--open-asset-viewer requires an asset GUID",
                { { "", "--open-asset-viewer requires an asset GUID" },
                  { "not-a-guid", "--open-asset-viewer requires a non-nil asset GUID" },
                  { kNilGuid, "--open-asset-viewer requires a non-nil asset GUID" } } },
            // --- renderer (32) ---
            { "--cluster-tile-size", G, "16", {}, [](C& c) { c.clusterTileSize = 16; },
                "--cluster-tile-size requires 16 or 32",
                { { "8", "--cluster-tile-size requires 16 or 32" },
                  { "x", "--cluster-tile-size requires an unsigned integer" } } },
            { "--cluster-depth-slices", G, "32", {}, [](C& c) { c.clusterDepthSlices = 32; },
                "--cluster-depth-slices requires 24 or 32",
                { { "16", "--cluster-depth-slices requires 24 or 32" },
                  { "-1", "--cluster-depth-slices requires an unsigned integer" } } },
            { "--shadow-directional-resolution", G, "2048", {}, [](C& c) {
                c.shadowSettings.directionalResolution = 2048; },
                "--shadow-directional-resolution requires 512, 1024, 2048, or 4096",
                { { "1536", "--shadow-directional-resolution requires 512, 1024, 2048, or 4096" },
                  { "4k", "--shadow-directional-resolution requires an unsigned integer" } } },
            { "--shadow-directional-lights", G, "1", {}, [](C& c) {
                c.shadowSettings.maximumDirectionalLights = 1; },
                "--shadow-directional-lights requires 1 or 2",
                { { "0", "--shadow-directional-lights requires 1 or 2" },
                  { "3", "--shadow-directional-lights requires 1 or 2" } } },
            { "--shadow-directional-source-diameter", G, "1.25", {}, [](C& c) {
                c.shadowSettings.directionalSourceAngularDiameterDegrees = 1.25f; },
                "--shadow-directional-source-diameter requires degrees in [0, 5]",
                { { "5.1", "--shadow-directional-source-diameter requires a finite value in "
                           "[0.000000, 5.000000]" } } },
            { "--shadow-directional-distance", G, "325", {}, [](C& c) {
                c.shadowSettings.directionalMaximumDistanceMeters = 325.0f; },
                "--shadow-directional-distance requires metres in [1, 100000]",
                { { "0", "--shadow-directional-distance requires a finite value in "
                         "[1.000000, 100000.000000]" } } },
            { "--shadow-directional-receiver-bias", G, "1.75", {}, [](C& c) {
                c.shadowSettings.directionalReceiverDepthBiasTexels = 1.75f; },
                "--shadow-directional-receiver-bias requires shadow texels in [0, 8]",
                { { "8.1", "--shadow-directional-receiver-bias requires a finite value in "
                           "[0.000000, 8.000000]" } } },
            { "--shadow-directional-receiver-plane-clamp", G, "2.5", {}, [](C& c) {
                c.shadowSettings.directionalReceiverPlaneClampTexels = 2.5f; },
                "--shadow-directional-receiver-plane-clamp requires shadow texels in [0, 8]",
                { { "-0.1", "--shadow-directional-receiver-plane-clamp requires a finite "
                            "value in [0.000000, 8.000000]" } } },
            { "--shadow-directional-normal-offset", G, "0.75", {}, [](C& c) {
                c.shadowSettings.directionalNormalOffsetTexels = 0.75f; },
                "--shadow-directional-normal-offset requires shadow texels in [0, 4]",
                { { "4.5", "--shadow-directional-normal-offset requires a finite value in "
                           "[0.000000, 4.000000]" } } },
            { "--shadow-filter", G, "fixed", {}, [](C& c) {
                c.shadowSettings.filterMode = ShadowFilterMode::FixedPcf; },
                "--shadow-filter requires fixed or pcss",
                { { "variance", "--shadow-filter requires fixed or pcss" } } },
            // M7.8.1.
            { "--shadow-representation", G, "virtual", {}, [](C& c) {
                c.shadowSettings.virtualMaps.representation =
                    ShadowRepresentation::VirtualMap; },
                "--shadow-representation requires conventional or virtual",
                { { "ray", "--shadow-representation requires conventional or virtual" } } },
            { "--shadow-virtual-resolution-bias", G, "-1", {}, [](C& c) {
                c.shadowSettings.virtualMaps.resolutionBias = -1.0f; },
                "--shadow-virtual-resolution-bias requires levels in [-2, 4]",
                { { "5", "--shadow-virtual-resolution-bias requires a finite value in "
                         "[-2.000000, 4.000000]" } } },
            { "--shadow-virtual-raster-pages", G, "4096", {}, [](C& c) {
                c.shadowSettings.virtualMaps.rasterPagesPerFrame = 4096; },
                "--shadow-virtual-raster-pages requires pages in [16, 16384]",
                { { "8", "--shadow-virtual-raster-pages requires pages in [16, 16384]" } } },
            { "--shadow-virtual-caster-triangles", G, "8000000", {}, [](C& c) {
                c.shadowSettings.virtualMaps.casterTrianglesPerFrame = 8'000'000; },
                "--shadow-virtual-caster-triangles requires a count in [100000, 4000000000]",
                { { "10", "--shadow-virtual-caster-triangles requires a count in "
                          "[100000, 4000000000]" } } },
            { "--shadow-virtual-pool-pages", G, "4096", {}, [](C& c) {
                c.shadowSettings.virtualMaps.poolPages = 4096; },
                "--shadow-virtual-pool-pages requires 2048, 4096, 8192, or 16384",
                { { "1000", "--shadow-virtual-pool-pages requires 2048, 4096, 8192, or "
                            "16384" } } },
            { "--shadow-spot-atlas-resolution", G, "4096", {}, [](C& c) {
                c.shadowSettings.spotAtlasResolution = 4096; },
                "--shadow-spot-atlas-resolution requires 2048, 4096, or 8192",
                { { "1024", "--shadow-spot-atlas-resolution requires 2048, 4096, or 8192" } } },
            { "--gbuffer-layout", G, "quality", {}, [](C& c) {
                c.gBufferLayout = GBufferLayout::CanonicalQuality; },
                "--gbuffer-layout requires reference, quality, or compact",
                { { "legacy", "unknown GBuffer layout" } } },
            { "--opaque-path", G, "visibility", {}, [](C& c) {
                c.opaquePath = OpaquePath::Visibility; },
                "--opaque-path requires auto, gbuffer or visibility",
                { { "forward", "unknown opaque path" } } },
            { "--geometry-path", G, "virtualized", {}, [](C& c) {
                c.geometryPath = GeometryPath::Virtualized; },
                "--geometry-path requires auto, indexed or virtualized",
                { { "meshlets", "unknown geometry path" } } },
            { "--geometry-error-pixels", G, "2", {}, [](C& c) { c.geometryErrorPixels = 2.0f; },
                "--geometry-error-pixels requires a value in [0.25,16]",
                { { "0", "geometry error pixels out of range" } } },
            { "--mesh-shaders", G, "off", {}, [](C& c) { c.meshShaders = false; },
                "--mesh-shaders requires on or off",
                { { "maybe", "unknown mesh shader state" } } },
            { "--geometry-freeze-culling-frame", G, "300", {}, [](C& c) {
                c.geometryFreezeCullingFrame = 300; },
                "--geometry-freeze-culling-frame requires a frame number", {} },
            { "--geometry-occlusion", G, "off", {}, [](C& c) { c.geometryOcclusion = false; },
                "--geometry-occlusion requires on or off",
                { { "maybe", "unknown geometry occlusion state" } } },
            { "--geometry-traversal", G, "off", {}, [](C& c) { c.geometryTraversal = false; },
                "--geometry-traversal requires on or off",
                { { "maybe", "unknown geometry traversal state" } } },
            { "--geometry-page-budget-mb", G, "256", {}, [](C& c) {
                c.geometryPageBudgetMiB = 256; },
                "--geometry-page-budget-mb requires a size in MiB",
                { { "70000", "geometry page budget out of range" } } },
            { "--geometry-shadow-casters", G, "off", {}, [](C& c) {
                c.geometryShadowCasters = false; },
                "--geometry-shadow-casters requires on or off",
                { { "maybe", "unknown geometry shadow caster state" } } },
            { "--geometry-shadow-one-sided", G, "off", {}, [](C& c) {
                c.geometryShadowOneSided = false; },
                "--geometry-shadow-one-sided requires on or off",
                { { "maybe", "unknown geometry shadow sidedness state" } } },
            { "--geometry-shadow-error-texels", G, "0.5", {}, [](C& c) {
                c.geometryShadowErrorTexels = 0.5f; },
                "--geometry-shadow-error-texels requires a value in [0.1,16]",
                { { "0", "geometry shadow error texels out of range" } } },
            { "--geometry-raster", G, "mesh", {}, [](C& c) {
                c.geometrySoftwareRaster = false; },
                "--geometry-raster requires mesh or hybrid",
                { { "compute", "unknown geometry rasterizer" } } },
            { "--geometry-shadow-raster", G, "hybrid", {}, [](C& c) {
                c.geometryShadowSoftwareRaster = true; },
                "--geometry-shadow-raster requires mesh or hybrid",
                { { "compute", "unknown geometry shadow rasterizer" } } },
            { "--geometry-raster-pixels", G, "2", {}, [](C& c) {
                c.geometrySoftwareTrianglePixels = 2.0f; },
                "--geometry-raster-pixels requires a value in [0.5,32]",
                { { "0", "geometry raster pixels out of range" } } },
            { "--indexed-occlusion", G, "on", {}, [](C& c) { c.indexedOcclusion = true; },
                "--indexed-occlusion requires on or off",
                { { "maybe", "unknown indexed occlusion state" } } },
            { "--geometry-debug", G, "triangles", {}, [](C& c) {
                c.geometryDebug = GeometryDebugView::Triangles; },
                "--geometry-debug requires off, triangles, clusters, levels or pages",
                { { "wireframe", "unknown geometry debug view" } } },
            { "--exposure-ev", G, "-2.5", {}, [](C& c) { c.manualExposureEv = -2.5; },
                "--exposure-ev requires a value",
                { { "17", "--exposure-ev requires a finite value in [-16, 16]" },
                  { "nan", "--exposure-ev requires a finite value in [-16, 16]" } } },
            { "--output-operator", G, "legacy", {}, [](C& c) {
                c.outputOperator = OutputTransformOperator::AcesFittedLegacy; },
                "--output-operator requires aces2, neutral, agx, pbr-neutral, legacy, or identity",
                { { "reinhard", "--output-operator requires aces2, neutral, agx, pbr-neutral, legacy, or identity" } } },
            // M9c C4.
            { "--reference-white-nits", G, "300", {}, [](C& c) {
                c.neutral.referenceWhiteNits = 300.0f;
                c.displayCommandLine.referenceWhite = true; },
                "--reference-white-nits requires a value",
                { { "20", "--reference-white-nits requires a finite luminance in "
                          "[80.000000, 1000.000000] nits" } } },
            { "--neutral-gamut-start", G, "0.65", {}, [](C& c) {
                c.neutral.gamutCompressionStart = 0.65f; },
                "--neutral-gamut-start requires a value",
                { { "1.5", "--neutral-gamut-start requires a finite value in "
                          "[0.000000, 0.990000]" } } },
            { "--grade-file", G, PROJECT_ROOT_DIR "assets/benchmarks/m9c/grades/warm-contrast.json",
                {}, [](C& c) {
                    std::string diagnostic;
                    (void)loadColorGradeFile(PROJECT_ROOT_DIR
                        "assets/benchmarks/m9c/grades/warm-contrast.json", c.grade, diagnostic); },
                "--grade-file requires a path",
                { { "missing-grade.json", "Cannot open grade file missing-grade.json" } } },
            { "--neutral-gamut-focus", G, "0.5", {}, [](C& c) {
                c.neutral.gamutCompressionFocus = 0.5f; },
                "--neutral-gamut-focus requires a value",
                { { "2", "--neutral-gamut-focus requires a finite value in "
                          "[0.000000, 1.000000]" } } },
            // M9d D2.
            { "--display-black-nits", G, "0.05", {}, [](C& c) {
                c.displayAdaptation.minimumNits = 0.05f;
                c.displayCommandLine.black = true; },
                "--display-black-nits requires a value",
                { { "50", "--display-black-nits requires a finite value in "
                          "[0.000000, 20.000000]" } } },
            { "--surround", G, "bright", {}, [](C& c) {
                c.displayAdaptation.surround = Color::Surround::Bright;
                c.displayCommandLine.surround = true; },
                "--surround requires dark, dim, or bright",
                { { "cinema", "--surround requires dark, dim, or bright" } } },
            { "--surround-strength", G, "0.5", {}, [](C& c) {
                c.displayAdaptation.surroundStrength = 0.5f;
                c.displayCommandLine.surroundStrength = true; },
                "--surround-strength requires a value",
                { { "3", "--surround-strength requires a finite value in "
                          "[0.000000, 1.000000]" } } },
            { "--surround-model", G, "bt2390", {}, [](C& c) {
                c.displayAdaptation.surroundModel = Color::SurroundModel::Bt2390;
                c.displayCommandLine.surroundModel = true; },
                "--surround-model requires appearance or bt2390",
                { { "cam16", "--surround-model requires appearance or bt2390" } } },
            // M9d D4.
            { "--color-observer", G, "cie1931", {}, [](C& c) {
                c.colorObserver = Color::StandardObserver::Cie1931TwoDegree; },
                "--color-observer requires cie1931 or cie2015",
                { { "cie1964", "--color-observer requires cie1931 or cie2015" } } },
            // M9d D5.
            { "--thin-film", G, "off", {}, [](C& c) { c.thinFilm = false; },
                "--thin-film requires on or off",
                { { "maybe", "--thin-film requires on or off" } } },
            { "--thin-film-strength", G, "0.5", {}, [](C& c) { c.thinFilmStrength = 0.5f; },
                "--thin-film-strength requires a value",
                { { "2", "--thin-film-strength requires a finite value in "
                         "[0.000000, 1.000000]" } } },
            { "--thin-film-model", G, "cosine", {}, [](C& c) { c.thinFilmLegacyCosine = true; },
                "--thin-film-model requires spectral or cosine",
                { { "rgb", "--thin-film-model requires spectral or cosine" } } },
            // M9d D7.
            { "--emissive-balance", G, "0.5", {}, [](C& c) { c.emissiveBalance = 0.5f; },
                "--emissive-balance requires a value",
                { { "2", "--emissive-balance requires a finite value in "
                         "[0.000000, 1.000000]" } } },
            { "--exposure-perceived-brightness", G, "0.5", {}, [](C& c) {
                    AutoExposureSettings settings{};
                    settings.perceivedBrightness = 0.5f;
                    c.autoExposureSettings = settings; },
                "--exposure-perceived-brightness requires a value",
                { { "2", "--exposure-perceived-brightness requires a finite value in "
                         "[0.000000, 1.000000]" } } },
            // M9d D6.
            { "--dispersion", G, "off", {}, [](C& c) { c.dispersion = false; },
                "--dispersion requires on or off",
                { { "maybe", "--dispersion requires on or off" } } },
            { "--dispersion-strength", G, "0.5", {}, [](C& c) { c.dispersionStrength = 0.5f; },
                "--dispersion-strength requires a value",
                { { "2", "--dispersion-strength requires a finite value in "
                         "[0.000000, 1.000000]" } } },
            { "--dispersion-samples", G, "2", {}, [](C& c) { c.dispersionSamples = 2; },
                "--dispersion-samples requires a count from 1 to 64",
                { { "0", "--dispersion-samples requires a count from 1 to 64" },
                  { "65", "--dispersion-samples requires a count from 1 to 64" } } },
            { "--dispersion-static-samples", G, "16", {},
                [](C& c) { c.dispersionStaticSamples = 16; },
                "--dispersion-static-samples requires a count from 1 to 64",
                { { "0", "--dispersion-static-samples requires a count from 1 to 64" },
                  { "65", "--dispersion-static-samples requires a count from 1 to 64" } } },
            // M9d D2b.
            { "--display-full-frame-nits", G, "240", {}, [](C& c) {
                c.displayFullFrameNits = 240.0f;
                c.displayCommandLine.fullFrame = true; },
                "--display-full-frame-nits requires a value",
                { { "-1", "--display-full-frame-nits requires a finite value in "
                          "[0.000000, 10000.000000]" } } },
            { "--display-test-pattern", G, "0,460,10000,0.1", {}, [](C& c) {
                c.displayTestPattern = { .active = true, .backgroundNits = 0.0f,
                    .patchNits = 460.0f, .symbolNits = 10000.0f, .patchAreaFraction = 0.1f }; },
                "--display-test-pattern requires BG,PATCH,PLUS,AREA",
                { { "0,460,10000", "--display-test-pattern requires BG,PATCH,PLUS,AREA" },
                  { "0,460,10000,0.1,5", "--display-test-pattern requires BG,PATCH,PLUS,AREA" },
                  { "0,460,10000,2", "--display-test-pattern requires a finite value in "
                          "[0.000000, 1.000000]" } } },
            { "--display-profile", G, "Peak 1000", {}, [](C& c) {
                c.displayProfile = "Peak 1000"; },
                "--display-profile requires a profile name or none",
                { { "", "--display-profile requires a profile name or none" } } },
            { "--display-calibration-file", G,
                PROJECT_ROOT_DIR "tests/core/fixtures/display-calibration.json", {},
                [](C& c) {
                    std::string diagnostic;
                    (void)loadDisplayCalibration(PROJECT_ROOT_DIR
                        "tests/core/fixtures/display-calibration.json",
                        c.displayCalibration, diagnostic);
                    c.displayCalibrationFile = PROJECT_ROOT_DIR
                        "tests/core/fixtures/display-calibration.json"; },
                "--display-calibration-file requires a path",
                { { "missing-calibration.json",
                    "Cannot open display calibration file missing-calibration.json" } } },
            // M9c C3.
            { "--output-lut", G, "pinned", {}, [](C& c) {
                c.outputLutMode = OutputLutMode::Pinned; },
                "--output-lut requires pinned or generated",
                { { "academy", "--output-lut requires pinned or generated" } } },
            { "--output-dither", G, "off", {}, [](C& c) {   // M9c C6
                c.outputDither.enabled = false; },
                "--output-dither requires on or off",
                { { "maybe", "--output-dither requires on or off" } } },
            { "--output-dither-strength", G, "0.5", {}, [](C& c) {
                c.outputDither.strength = 0.5f; },
                "--output-dither-strength requires a value",
                { { "3", "--output-dither-strength requires a finite value in "
                          "[0.000000, 2.000000]" } } },
            { "--volume-grade-fold", G, "off", {}, [](C& c) {   // M9c C5e
                c.volumeGradeFold = false; },
                "--volume-grade-fold requires on or off",
                { { "maybe", "--volume-grade-fold requires on or off" } } },
            { "--display-peak-source", G, "edid", {}, [](C& c) {
                c.peakSource = DisplayPeakSource::MonitorEdid; },
                "--display-peak-source requires setting, windows, or edid",
                { { "panel", "--display-peak-source requires setting, windows, or edid" } } },
            { "--aces2-gamut-edge", G, "academy", {}, [](C& c) {
                c.aces2AcademyExactGamutEdge = true; },
                "--aces2-gamut-edge requires smooth or academy",
                { { "exact", "--aces2-gamut-edge requires smooth or academy" } } },
            { "--output-transport", G, "hdr10", {}, [](C& c) {
                c.outputTransport = Color::OutputTransport::Hdr10Pq; },
                "--output-transport requires auto, sdr, scrgb, or hdr10",
                { { "dolby-vision", "--output-transport requires auto, sdr, scrgb, or hdr10" } } },
            { "--paper-white-nits", G, "250", {}, [](C& c) { c.paperWhiteNits = 250.0; },
                "--paper-white-nits requires a value",
                { { "20", "--paper-white-nits requires a finite luminance in "
                          "[80.000000, 1000.000000] nits" } } },
            { "--peak-nits", G, "1200", {}, [](C& c) {
                c.peakNits = 1200.0;
                c.displayCommandLine.peak = true; },
                "--peak-nits requires a value",
                { { "50", "--peak-nits requires a finite luminance in "
                          "[100.000000, 10000.000000] nits" } } },
            { "--debug-view", G, "depth", {}, [](C& c) { c.debugView = RenderDebugView::Depth; },
                "--debug-view requires a view name",
                { { "bogus", "Unknown debug view: bogus" }, { "", "Unknown debug view: " } } },
            { "--experimental-shadow-lod-error-texels", G, "1.5", {}, [](C& c) {
                c.experimentalShadowLodErrorTexels = 1.5f; },
                "--experimental-shadow-lod-error-texels requires a texel threshold",
                { { "0", "--experimental-shadow-lod-error-texels requires a finite value in "
                         "[0.010000, 64.000000]" } } },
            { "--shadow-lod-max-level", G, "2", {}, [](C& c) { c.shadowLodMaximumLevel = 2; },
                "--shadow-lod-max-level requires 0..15 (zero pins LOD0)",
                { { "16", "--shadow-lod-max-level requires 0..15" },
                  { "a", "--shadow-lod-max-level requires an unsigned integer" } } },
            { "--experimental-gpu-lod-error-pixels", G, "2.5", {}, [](C& c) {
                c.experimentalGpuLodErrorPixels = 2.5f; },
                "--experimental-gpu-lod-error-pixels requires a pixel threshold",
                { { "65", "--experimental-gpu-lod-error-pixels requires a finite value in "
                          "[0.010000, 64.000000]" } } },
            { "--gpu-lod-max-level", G, "0", {}, [](C& c) { c.gpuLodMaximumLevel = 0; },
                "--gpu-lod-max-level requires 0..15 (zero pins LOD0)",
                { { "16", "--gpu-lod-max-level requires 0..15" } } },
            { "--gpu-lod-hysteresis-fraction", G, "0.25", {}, [](C& c) {
                c.gpuLodHysteresisFraction = 0.25f; },
                "--gpu-lod-hysteresis-fraction requires 0..0.5",
                { { "0.51", "--gpu-lod-hysteresis-fraction requires a finite value in "
                            "[0.000000, 0.500000]" } } },
            { "--experimental-probe-lod-error-pixels", G, "3.5", {}, [](C& c) {
                c.experimentalProbeLodErrorPixels = 3.5f; },
                "--experimental-probe-lod-error-pixels requires a pixel threshold",
                { { "inf", "--experimental-probe-lod-error-pixels requires a finite value in "
                           "[0.010000, 64.000000]" } } },
            { "--probe-lod-max-level", G, "3", {}, [](C& c) { c.probeLodMaximumLevel = 3; },
                "--probe-lod-max-level requires 0..15 (zero pins LOD0)",
                { { "16", "--probe-lod-max-level requires 0..15" } } },
            { "--experimental-depth-pyramid", G, {}, {}, [](C& c) {
                c.experimentalDepthPyramid = true; }, {}, {} },
            { "--experimental-depth-occlusion-query", G, {}, {}, [](C& c) {
                c.experimentalDepthPyramid = true;
                c.experimentalDepthOcclusionQuery = true; }, {}, {} },
            { "--experimental-depth-occlusion-rejection", G, {}, {}, [](C& c) {
                c.experimentalDepthPyramid = true;
                c.experimentalDepthOcclusionQuery = true;
                c.experimentalDepthOcclusionRejection = true; }, {}, {} },
            // M7R R4c.4 (after the frozen parser): `off` is checked separately.
            { "--pipeline-cache", G, "out/m7r/pipeline-cache", {}, [](C& c) {
                c.pipelineCacheDirectory = "out/m7r/pipeline-cache"; },
                "--pipeline-cache requires a directory or off",
                { { "", "--pipeline-cache requires a directory or off" } } },
            // M7R R4b.4 (not in the 6b000ad parser); on by default since R4b.6.
            { "--render-graph-aliasing", G, "off", {}, [](C& c) {
                c.renderGraphAliasing = false; },
                "--render-graph-aliasing requires on or off",
                { { "yes", "--render-graph-aliasing requires on or off" },
                  { "", "--render-graph-aliasing requires on or off" } } },
            // M9 G5b; off by default.
            // M9.2; TAA by default since M9.7, so the row selects none.
            { "--anti-aliasing", G, "none", {}, [](C& c) {
                c.antiAliasing = AntiAliasingMode::None; },
                "--anti-aliasing requires none or taa",
                { { "fxaa", "--anti-aliasing requires none or taa" },
                  { "", "--anti-aliasing requires none or taa" } } },
            { "--taa-settings", G, "0.8,0.95,16,1.25,2,1.5,0.97", {}, [](C& c) {
                c.taaTuning = TemporalAntiAliasingTuning{ 0.8f, 0.95f, 16.0f, 1.25f, 2.0f, 1.5f, 0.97f }; },
                "--taa-settings requires seven comma-separated numbers",
                { { "1,2", "--taa-settings requires seven comma-separated numbers" },
                  { "0.8,0.95,16,1.25,2,1.5,0.97,7", "--taa-settings requires seven comma-separated numbers" },
                  { "", "--taa-settings requires seven comma-separated numbers" } } },
            // M9.5; auto by default since M9.7, so the row selects manual.
            { "--exposure", G, "manual", {}, [](C& c) {
                c.exposureMode = ExposureMode::Manual; },
                "--exposure requires manual or auto",
                { { "automatic", "--exposure requires manual or auto" },
                  { "", "--exposure requires manual or auto" } } },
            { "--auto-exposure-settings", G, "-8,16,0.05,0.95,-2,18,2.5,1.5,0.5", {}, [](C& c) {
                c.autoExposureSettings = AutoExposureSettings{ -8.0f, 16.0f, 0.05f, 0.95f,
                    -2.0f, 18.0f, 2.5f, 1.5f, 0.5f }; },
                "--auto-exposure-settings requires nine comma-separated numbers",
                { { "1,2", "--auto-exposure-settings requires nine comma-separated numbers" },
                  { "-8,16,0.05,0.95,-2,18,2.5,1.5,0.5,1",
                    "--auto-exposure-settings requires nine comma-separated numbers" },
                  { "-8,16,0.05,0.95,-2,18,2.5,1.5,", "--auto-exposure-settings requires nine comma-separated numbers" },
                  { "16,-8,0.05,0.95,-2,18,2.5,1.5,0.5",
                    "--auto-exposure-settings requires nine comma-separated numbers" },
                  { "-8,16,0.9,0.1,-2,18,2.5,1.5,0.5",
                    "--auto-exposure-settings requires nine comma-separated numbers" },
                  { "-8,16,0.05,0.95,-2,18,2.5,1.5,2",
                    "--auto-exposure-settings requires nine comma-separated numbers" },
                  { "", "--auto-exposure-settings requires nine comma-separated numbers" } } },
            // M9.4; on (subtle) by default since M9.7, so the row selects off.
            { "--bloom", G, "off", {}, [](C& c) { c.bloom.enabled = false; },
                "--bloom requires off or on",
                { { "yes", "--bloom requires off or on" },
                  { "", "--bloom requires off or on" } } },
            // M9c C7: off by default, so the row selects on.
            { "--motion-blur", G, "on", {}, [](C& c) { c.motionBlur.enabled = true; },
                "--motion-blur requires off or on",
                { { "yes", "--motion-blur requires off or on" } } },
            { "--motion-blur-settings", G, "0.5,270,48,24", {}, [](C& c) {
                c.motionBlur.strength = 0.5f;
                c.motionBlur.shutterAngleDegrees = 270.0f;
                c.motionBlur.maxRadiusPixels = 48u;
                c.motionBlur.samples = 24u; },
                "--motion-blur-settings requires four comma-separated numbers",
                { { "1,180,4,16", "--motion-blur-settings requires four comma-separated numbers" },
                  { "1,180,32", "--motion-blur-settings requires four comma-separated numbers" } } },
            // Optimized by default since gate 3, so the row selects full.
            { "--motion-blur-quality", G, "full", {}, [](C& c) {
                    c.motionBlur.quality = MotionBlurQuality::Full; },
                "--motion-blur-quality requires full or optimized",
                { { "fast", "--motion-blur-quality requires full or optimized" } } },
            { "--motion-blur-order", G, "before-taa", {}, [](C& c) {
                    c.motionBlur.beforeTemporalAa = true; },
                "--motion-blur-order requires after-taa or before-taa",
                { { "before", "--motion-blur-order requires after-taa or before-taa" } } },
            // M9c C8: off by default, so the row selects on.
            { "--depth-of-field", G, "on", {}, [](C& c) { c.depthOfField.enabled = true; },
                "--depth-of-field requires off or on",
                { { "yes", "--depth-of-field requires off or on" } } },
            { "--depth-of-field-settings", G, "0.5,48,12", {}, [](C& c) {
                c.depthOfField.strength = 0.5f;
                c.depthOfField.maxRadiusPixels = 48u;
                c.depthOfField.rings = 12u; },
                "--depth-of-field-settings requires three comma-separated numbers",
                { { "1,4,8", "--depth-of-field-settings requires three comma-separated numbers" },
                  { "1,32,1", "--depth-of-field-settings requires three comma-separated numbers" },
                  { "1,32", "--depth-of-field-settings requires three comma-separated numbers" } } },
            // Before TAA by default since C8b, so the row selects after.
            { "--depth-of-field-order", G, "after-taa", {}, [](C& c) {
                    c.depthOfField.beforeTemporalAa = false; },
                "--depth-of-field-order requires after-taa or before-taa",
                { { "before", "--depth-of-field-order requires after-taa or before-taa" } } },
            // Optimized by default since gate 3, so the row selects full.
            { "--depth-of-field-quality", G, "full", {}, [](C& c) {
                    c.depthOfField.quality = DepthOfFieldQuality::Full; },
                "--depth-of-field-quality requires full or optimized",
                { { "fast", "--depth-of-field-quality requires full or optimized" } } },
            // M9c C9: off by default, so the rows select on.
            { "--lens-vignette", G, "1.5,3,0.5", {}, [](C& c) {
                c.lensEffects.vignette = true;
                c.lensEffects.vignetteIntensity = 1.5f;
                c.lensEffects.vignetteFalloff = 3.0f;
                c.lensEffects.vignetteRoundness = 0.5f; },
                "--lens-vignette requires off or three comma-separated numbers",
                { { "1,3", "--lens-vignette requires off or three comma-separated numbers" },
                  { "5,3,1", "--lens-vignette requires off or three comma-separated numbers" } } },
            { "--lens-chromatic-aberration", G, "1,7", {}, [](C& c) {
                c.lensEffects.chromaticAberration = true;
                c.lensEffects.chromaticAberrationStrength = 1.0f;
                c.lensEffects.chromaticAberrationSamples = 7u; },
                "--lens-chromatic-aberration requires off or two comma-separated numbers",
                { { "1,2", "--lens-chromatic-aberration requires off or two comma-separated numbers" },
                  { "on", "--lens-chromatic-aberration requires off or two comma-separated numbers" } } },
            { "--lens-grain", G, "0.5,2,0.5,1", {}, [](C& c) {
                c.lensEffects.filmGrain = true;
                c.lensEffects.grainIntensity = 0.5f;
                c.lensEffects.grainSize = 2.0f;
                c.lensEffects.grainColour = 0.5f;
                c.lensEffects.grainResponse = 1.0f; },
                "--lens-grain requires off or four comma-separated numbers",
                { { "0.5,2,0.5", "--lens-grain requires off or four comma-separated numbers" },
                  { "2,2,0.5,1", "--lens-grain requires off or four comma-separated numbers" } } },
            { "--lens-flare", G, "2,4,4,1.5,0.5,2,6,30", {}, [](C& c) {
                c.lensEffects.flare = true;
                c.lensEffects.flareIntensity = 2.0f;
                c.lensEffects.flareThreshold = 4.0f;
                c.lensEffects.flareGhosts = 4u;
                c.lensEffects.flareGhostSize = 1.5f;
                c.lensEffects.flareStarburst = 0.5f;
                c.lensEffects.flareStarburstLength = 2.0f;
                c.lensEffects.flareBlades = 6;
                c.lensEffects.flareBladeRotationDegrees = 30.0f; },
                "--lens-flare requires off or eight comma-separated numbers",
                { { "1,2,6,1,1,1,7", "--lens-flare requires off or eight comma-separated numbers" },
                  { "1,2,9,1,1,1,7,0", "--lens-flare requires off or eight comma-separated numbers" } } },
            // M7-AF; 16x by default, so the row selects off.
            { "--texture-anisotropy", G, "1", {}, [](C& c) { c.textureAnisotropy = 1u; },
                "--texture-anisotropy requires 1, 2, 4, 8 or 16",
                { { "3", "--texture-anisotropy requires 1, 2, 4, 8 or 16" },
                  { "32", "--texture-anisotropy requires 1, 2, 4, 8 or 16" },
                  { "0", "--texture-anisotropy requires 1, 2, 4, 8 or 16" },
                  { "16x", "--texture-anisotropy requires 1, 2, 4, 8 or 16" },
                  { "", "--texture-anisotropy requires 1, 2, 4, 8 or 16" } } },
            { "--bloom-settings", G, "0.1,2,0.5,5,0", {}, [](C& c) {
                c.bloom.intensity = 0.1f; c.bloom.threshold = 2.0f; c.bloom.knee = 0.5f;
                c.bloom.levels = 5u; c.bloom.karis = BloomKarisMode::Off; },
                "--bloom-settings requires five comma-separated numbers",
                { { "0.1,2,0.5,5", "--bloom-settings requires five comma-separated numbers" },
                  { "0.1,2,0.5,5,1,1", "--bloom-settings requires five comma-separated numbers" },
                  { "0.1,2,0.5,5,3", "--bloom-settings requires five comma-separated numbers" },
                  { "0.1,2,0.5,5,", "--bloom-settings requires five comma-separated numbers" },
                  { "1.5,0,0,6,1", "--bloom-settings requires five comma-separated numbers" },
                  { "0.04,-1,0,6,1", "--bloom-settings requires five comma-separated numbers" },
                  { "0.04,0,0,9,1", "--bloom-settings requires five comma-separated numbers" },
                  { "0.04,0,0,2.5,1", "--bloom-settings requires five comma-separated numbers" },
                  { "0.04,0,0,0,1", "--bloom-settings requires five comma-separated numbers" },
                  { "0.04,0,0,6,0.5", "--bloom-settings requires five comma-separated numbers" },
                  { "", "--bloom-settings requires five comma-separated numbers" } } },
            { "--temporal-jitter", G, "on", {}, [](C& c) {
                c.temporalJitter = true; },
                "--temporal-jitter requires on or off",
                { { "yes", "--temporal-jitter requires on or off" },
                  { "", "--temporal-jitter requires on or off" } } },
            // M9 G6c; 8 by default.
            { "--temporal-jitter-sequence", G, "64", {}, [](C& c) {
                c.temporalJitterSequenceLength = 64; },
                "--temporal-jitter-sequence requires a phase count from 1 to 4096",
                { { "0", "--temporal-jitter-sequence requires a phase count from 1 to 4096" },
                  { "4097", "--temporal-jitter-sequence requires a phase count from 1 to 4096" },
                  { "", "--temporal-jitter-sequence requires a phase count from 1 to 4096" } } },
            // M7R R4d.1 (not in the 6b000ad parser); auto by default.
            { "--upload-queue", G, "graphics", {}, [](C& c) {
                c.uploadQueue = UploadQueueMode::Graphics; },
                "--upload-queue requires auto, graphics or legacy-blocking",
                { { "transfer", "--upload-queue requires auto, graphics or legacy-blocking" },
                  { "", "--upload-queue requires auto, graphics or legacy-blocking" } } },
            // M7.10.D; on by default, so the row selects off.
            { "--gpu-crash-checkpoints", G, "off", {}, [](C& c) {
                c.gpuCrashCheckpoints = false; },
                "--gpu-crash-checkpoints requires on or off",
                { { "yes", "--gpu-crash-checkpoints requires on or off" },
                  { "", "--gpu-crash-checkpoints requires on or off" } } },
            // --- qualification (46) ---
            { "--validate-texture-residency-churn", Q, {}, {}, [](C& c) {
                c.validateTextureResidencyChurn = true; }, {}, {} },
            { "--validate-reflection-probes", Q, {}, {}, [](C& c) {
                c.validateReflectionProbes = true; }, {}, {} },
            { "--validate-ordinary2-capture", Q, {}, {}, [](C& c) {
                c.validateOrdinary2Capture = true; }, {}, {} },
            { "--validate-ordinary2-fallback", Q, {}, {}, [](C& c) {
                c.validateOrdinary2Fallback = true; }, {}, {} },
            { "--validate-ordinary2-resize", Q, {}, {}, [](C& c) {
                c.validateOrdinary2Resize = true; }, {}, {} },
            { "--validate-weighted-oit-resize", Q, {}, {}, [](C& c) {
                c.validateWeightedOitResize = true; }, {}, {} },
            { "--validate-deep-layered-capture", Q, {}, {}, [](C& c) {
                c.validateDeepLayeredCapture = true; }, {}, {} },
            { "--validate-deep-layered-lifecycle", Q, {}, {}, [](C& c) {
                c.validateDeepLayeredLifecycle = true; }, {}, {} },
            { "--validate-output-transport-switch", Q, {}, {}, [](C& c) {
                c.validateOutputTransportSwitch = true; }, {}, {} },
            { "--deep-layered-validation-quality", Q, "cinematic8", {}, [](C& c) {
                c.deepLayeredCaptureQuality = TransparencyQuality::Cinematic8; },
                "--deep-layered-validation-quality requires hero4 or cinematic8",
                { { "ordinary2", "--deep-layered-validation-quality requires hero4 or cinematic8" } } },
            { "--validate-texture-table-scale", Q, "8192", {}, [](C& c) {
                c.validateTextureTableScale = 8192; },
                "--validate-texture-table-scale requires a view count",
                { { "0", "--validate-texture-table-scale requires 1..65535 views" },
                  { "65536", "--validate-texture-table-scale requires 1..65535 views" },
                  { "x", "--validate-texture-table-scale requires an unsigned integer" } } },
            { "--validate-material-table-scale", Q, "65536", {}, [](C& c) {
                c.validateMaterialTableScale = 65536; },
                "--validate-material-table-scale requires a record count",
                { { "65537", "--validate-material-table-scale requires 1..65536 records" } } },
            { "--validate-light-table-scale", Q, "4096", {}, [](C& c) {
                c.validateLightTableScale = 4096; },
                "--validate-light-table-scale requires a record count",
                { { "0", "--validate-light-table-scale requires 1..65536 records" } } },
            { "--cluster-stress-lights", Q, "512", {}, [](C& c) {
                c.clusterStressLightCount = 512; },
                "--cluster-stress-lights requires a light count",
                { { "65537", "--cluster-stress-lights requires 1..65536 lights" } } },
            { "--benchmark", Q, "material_lab_v1", {}, [](C& c) {
                c.benchmarkId = "material_lab_v1"; },
                "--benchmark requires a fixture ID",
                { { "", "--benchmark requires a fixture ID" } } },
            { "--benchmark-manifest", Q, "assets/m.json", {}, [](C& c) {
                c.benchmarkManifest = "assets/m.json"; },
                "--benchmark-manifest requires a path",
                { { "", "--benchmark-manifest requires a path" } } },
            { "--benchmark-disable-local-shadows", Q, {}, {}, [](C& c) {
                c.disableBenchmarkLocalShadows = true; }, {}, {} },
            { "--select-benchmark-entity", Q, {}, {}, [](C& c) {
                c.selectBenchmarkEntity = true; }, {}, {} },
            { "--weighted-oit-order-seed", Q, "63", {}, [](C& c) { c.weightedOitOrderSeed = 63; },
                "--weighted-oit-order-seed requires an unsigned integer",
                { { "-1", "--weighted-oit-order-seed requires an unsigned integer" } } },
            { "--reference-direct-gbuffer", Q, {}, {}, [](C& c) {
                c.forceDirectGBufferReference = true; }, {}, {} },
            { "--reference-direct-shadows", Q, {}, {}, [](C& c) {
                c.forceDirectShadowReference = true; }, {}, {} },
            { "--reference-direct-probe-capture", Q, {}, {}, [](C& c) {
                c.forceDirectProbeCaptureReference = true; }, {}, {} },
            { "--shadow-indirect-qualification-oracle", Q, {}, {}, [](C& c) {
                c.shadowIndirectQualificationOracle = true; }, {}, {} },
            { "--gpu-lod-qualification-oracle", Q, {}, {}, [](C& c) {
                c.gpuLodQualificationOracle = true; }, {}, {} },
            { "--probe-lod-qualification-oracle", Q, {}, {}, [](C& c) {
                c.probeLodQualificationOracle = true; }, {}, {} },
            { "--depth-occlusion-qualification-oracle", Q, {}, {}, [](C& c) {
                c.depthOcclusionQualificationOracle = true; }, {}, {} },
            { "--qualification-indirect-stream-digest", Q, {}, {}, [](C& c) {
                c.indirectStreamDigest = true; }, {}, {} },
            // M7R R5c.1 (not in 6b000ad).
            { "--qualification-caster-revision-oracle", Q, {}, {}, [](C& c) {
                c.casterRevisionOracle = true; }, {}, {} },
            // M7R R5c.5 (not in 6b000ad).
            { "--qualification-extraction-verifier", Q, {}, {}, [](C& c) {
                c.extractionVerifier = true; }, {}, {} },
            // M7R R4b.5 (not in 6b000ad): implies --render-graph-aliasing on.
            { "--qualification-alias-poison", Q, {}, {}, [](C& c) {
                c.renderGraphAliasing = true;
                c.aliasPoison = true; }, {}, {} },
            // M7R R4c.0 (not in 6b000ad): requires --profile-cpu-output.
            { "--qualification-scripted-changes", Q, "hitch.json",
                { "--profile-cpu-output", "p.jsonl" }, [](C& c) {
                c.scriptedChanges = "hitch.json"; c.enableCpuProfiling = true;
                c.cpuProfileOutput = "p.jsonl"; },
                "--qualification-scripted-changes requires a path",
                { { "", "--qualification-scripted-changes requires a path" } } },
            // M7R R5b.3 starvation test (not in 6b000ad).
            { "--qualification-background-cook", Q, "models/source.gltf", {}, [](C& c) {
                c.backgroundCookSource = "models/source.gltf"; },
                "--qualification-background-cook requires a path",
                { { "", "--qualification-background-cook requires a path" } } },
            { "--qualification-frame-task-probe", Q, {}, {}, [](C& c) {
                c.frameTaskProbe = true; }, {}, {} },
            // M7R R5c.8 allocation trace (not in 6b000ad).
            { "--qualification-allocation-trace", Q, {}, {}, [](C& c) {
                c.allocationTrace = true; c.enableCpuProfiling = true; }, {}, {} },
            // M9 G7.
            { "--qualification-probe-finalize-drain", Q, {}, {}, [](C& c) {
                c.probeFinalizeDrain = true; }, {}, {} },
            // M9.5.
            { "--qualification-exposure-trace", Q, {}, {}, [](C& c) {
                c.exposureTrace = true; }, {}, {} },
            // M9c C1d.
            { "--qualification-physical-camera", Q, "8,0.01,100,1", {}, [](C& c) {
                c.physicalCamera = std::array<float, 4>{ 8.0f, 0.01f, 100.0f, 1.0f }; },
                "--qualification-physical-camera requires four comma-separated numbers",
                { { "8,0.01,100", "--qualification-physical-camera requires four comma-separated numbers" },
                  { "8,0.01,100,1,2", "--qualification-physical-camera requires four comma-separated numbers" } } },
            // M9c C8.
            { "--qualification-lens", Q, "2.8,3,7,0.25,10", {}, [](C& c) {
                c.lens = std::array<float, 5>{ 2.8f, 3.0f, 7.0f, 0.25f, 10.0f }; },
                "--qualification-lens requires five comma-separated numbers",
                { { "2.8,3,7,0.25", "--qualification-lens requires five comma-separated numbers" },
                  { "0.5,3,7,0,0", "--qualification-lens requires an f-number in [0.7, 64], a "
                      "positive focus distance, 0-16 blades and curvature in [0, 1]" } } },
            // M9c C9.
            { "--qualification-vignette", Q, "0.75", {}, [](C& c) { c.naturalVignette = 0.75f; },
                "--qualification-vignette requires a strength in [0, 1]",
                { { "2", "--qualification-vignette requires a strength in [0, 1]" } } },
            // M9c C3.
            // M9c C5b.
            { "--qualification-volume-grade", Q, "grade.json", {}, [](C& c) {
                c.volumeGradeFile = std::filesystem::path("grade.json"); },
                "--qualification-volume-grade requires a path", {} },
            { "--qualification-output-screenshot", Q, "12", {}, [](C& c) {
                c.outputScreenshotFrame = 12; },
                "--qualification-output-screenshot requires a frame index",
                { { "x", "--qualification-output-screenshot requires an unsigned integer" } } },
            // M7.10.D.
            { "--qualification-simulate-device-lost-report", Q, "30", {}, [](C& c) {
                c.simulateDeviceLostReportFrame = 30; },
                "--qualification-simulate-device-lost-report requires a frame index",
                { { "x", "--qualification-simulate-device-lost-report requires an unsigned integer" } } },
            { "--validate-depth-pyramid-capture", Q, {}, {}, [](C& c) {
                c.experimentalDepthPyramid = true; c.validateDepthPyramidCapture = true; },
                {}, {} },
            { "--validate-depth-pyramid-resize", Q, {}, {}, [](C& c) {
                c.experimentalDepthPyramid = true; c.validateDepthPyramidResize = true; },
                {}, {} },
            { "--gpu-lod-minimum-resident-level", Q, "2", {}, [](C& c) {
                c.gpuLodMinimumResidentLevel = 2; },
                "--gpu-lod-minimum-resident-level requires 0..15",
                { { "16", "--gpu-lod-minimum-resident-level requires 0..15" } } },
            // M7.9.3c.
            { "--progressive-publication", Q, {}, {}, [](C& c) {
                c.progressivePublication = true; }, {}, {} },
            { "--texture-stream-budget-mib", Q, "8", {}, [](C& c) {
                c.textureStreamBudgetMib = 8; },
                "--texture-stream-budget-mib requires a positive integer",
                { { "0", "--texture-stream-budget-mib requires 1..65536" },
                  { "x", "--texture-stream-budget-mib requires an unsigned integer" } } },
            { "--texture-stream-budget-us", Q, "250", {}, [](C& c) {
                c.textureStreamBudgetMicroseconds = 250; },
                "--texture-stream-budget-us requires a positive integer",
                { { "0", "--texture-stream-budget-us requires a positive integer" },
                  { "x", "--texture-stream-budget-us requires an unsigned integer" } } },
            { "--capture-frame", Q, "7", { "--capture-directory", "out/cap" }, [](C& c) {
                c.captureFrameIndex = 7; c.captureDirectory = "out/cap"; },
                "--capture-frame requires a measured-frame index",
                { { "x", "--capture-frame requires an unsigned integer" } } },
            // M9 G6c capture sequences and benchmark time hold.
            { "--capture-frames", Q, "4:9:2", { "--capture-directory", "out/cap" }, [](C& c) {
                c.captureFrameRange = CaptureFrameRange{ 4, 9, 2 };
                c.captureDirectory = "out/cap"; },
                "--capture-frames requires a measured-frame range",
                { { "9:4", kCaptureFramesMessage }, { "4", kCaptureFramesMessage },
                  { "4:9:0", kCaptureFramesMessage }, { "a:9", kCaptureFramesMessage },
                  { "4:9:2:1", kCaptureFramesMessage }, { "-1:9", kCaptureFramesMessage },
                  { "", kCaptureFramesMessage } } },
            { "--benchmark-hold-frame", Q, "130", { "--benchmark", "m9_tf_pan_v1" }, [](C& c) {
                c.benchmarkHoldFrame = 130; c.benchmarkId = "m9_tf_pan_v1"; },
                "--benchmark-hold-frame requires a benchmark frame index",
                { { "x", "--benchmark-hold-frame requires an unsigned integer" } } },
            // M9c C7: the shutter-accumulation reference.
            { "--benchmark-shutter-samples", Q, "64,0.5",
                { "--benchmark", "m9_tf_pan_v1", "--benchmark-hold-frame", "300" }, [](C& c) {
                c.benchmarkShutterSamples = 64; c.benchmarkShutterFrames = 0.5;
                c.benchmarkHoldFrame = 300; c.benchmarkId = "m9_tf_pan_v1"; },
                "--benchmark-shutter-samples requires N,SHUTTER",
                { { "64", "--benchmark-shutter-samples requires N,SHUTTER" },
                  { "0,0.5", "--benchmark-shutter-samples requires N in [1, 4096] and SHUTTER in [0, 4] frames" } } },
            // M7C P1; repeatable (see the accumulation check below).
            { "--benchmark-model-artifact", Q, "out/b.irartifact", { "--benchmark", "m7c_pc3" },
                [](C& c) {
                    c.benchmarkModelArtifacts = { "out/b.irartifact" };
                    c.benchmarkId = "m7c_pc3"; },
                "--benchmark-model-artifact requires a path",
                { { "", "--benchmark-model-artifact requires a path" } } },
            { "--capture-directory", Q, "out/cap", { "--capture-frame", "0" }, withCapture,
                "--capture-directory requires a path",
                { { "", "--capture-directory requires a path" } } },
            { "--capture-point", Q, "final-output", {}, [](C& c) {
                c.capturePoint = FrameCapturePoint::FinalOutput; },
                "--capture-point requires scene, scene-resolved, final-sdr, or final-output",
                { { "swapchain", "--capture-point requires scene, scene-resolved, final-sdr, or final-output" } } },
            // M9c C2.
            { "--capture-format", Q, "png-pq,jxr,pfm,jxr",
                { "--capture-frame", "0", "--capture-directory", "out/cap",
                  "--capture-point", "final-output", "--output-transport", "scrgb" },
                [](C& c) {
                    c.captureFrameIndex = 0;
                    c.captureDirectory = "out/cap";
                    c.capturePoint = FrameCapturePoint::FinalOutput;
                    c.outputTransport = Color::OutputTransport::ScRgb;
                    c.captureImageFormats = { CaptureImageFormat::Pfm,
                        CaptureImageFormat::JpegXrScRgb, CaptureImageFormat::PngPq }; },
                "--capture-format requires a format list",
                { { "tiff", kCaptureFormatMessage }, { "", kCaptureFormatMessage },
                  { "pfm,,jxr", kCaptureFormatMessage }, { "jxr,", kCaptureFormatMessage },
                  { "PFM", kCaptureFormatMessage } } },
            // M9c C8.
            { "--benchmark-aperture-samples", Q, "256",
                { "--benchmark", "m9_tf_pan_v1", "--benchmark-hold-frame", "300",
                  "--qualification-lens", "2.8,3,7,0,0" }, [](C& c) {
                c.benchmarkApertureSamples = 256; c.benchmarkHoldFrame = 300;
                c.benchmarkId = "m9_tf_pan_v1";
                c.lens = std::array<float, 5>{ 2.8f, 3.0f, 7.0f, 0.0f, 0.0f }; },
                "--benchmark-aperture-samples requires N in [1, 4096]",
                { { "0", "--benchmark-aperture-samples requires N in [1, 4096]" } } },
            // M7.8.
            { "--benchmark-light-samples", Q, "256,0.535",
                { "--benchmark", "m9_tf_pan_v1", "--benchmark-hold-frame", "300" }, [](C& c) {
                c.benchmarkLightSamples = 256; c.benchmarkLightSunDiameterDegrees = 0.535f;
                c.benchmarkHoldFrame = 300; c.benchmarkId = "m9_tf_pan_v1"; },
                "--benchmark-light-samples requires N,SUN_DEGREES",
                { { "0,0.5", "--benchmark-light-samples requires N in [1, 4096] and "
                        "SUN_DEGREES in [0, 20]" },
                  { "256", "--benchmark-light-samples requires N,SUN_DEGREES" } } },
            { "--capture-accumulate", Q, {}, { "--capture-frames", "4:9", "--capture-directory",
                "out/cap" }, [](C& c) {
                c.captureFrameRange = CaptureFrameRange{ 4, 9, 1 };
                c.captureDirectory = "out/cap"; c.captureAccumulate = true; }, {}, {} },
            { "--require-capture-signal", Q, {}, captureContext, [withCapture](C& c) {
                withCapture(c); c.requireCaptureSignal = true; }, {}, {} },
            { "--profile-cpu-output", Q, "profiles/run.jsonl", {}, [](C& c) {
                c.enableCpuProfiling = true; c.cpuProfileOutput = "profiles/run.jsonl"; },
                "--profile-cpu-output requires a path",
                { { "", "--profile-cpu-output requires a path" } } },
            { "--cache-state", Q, "manually-cold-os-driver-cache", {}, [](C& c) {
                c.cacheState = "manually-cold-os-driver-cache"; },
                "--cache-state requires a state name",
                { { "cold", "Unknown cache state: cold" }, { "", "Unknown cache state: " } } },
        };
    }

    Args acceptedArgs(const FlagCase& row) {
        Args args{ row.name };
        if (!row.validValue.empty() || !row.missingMessage.empty()) {
            args.push_back(row.validValue);
        }
        args.insert(args.end(), row.context.begin(), row.context.end());
        return args;
    }

    bool testFlagTable() {
        const std::vector<FlagCase> table = flagTable();
        CombinedConfig scratch{};
        Cli::CliOptionRegistry registry;
        registerEngineOptions(registry, scratch);

        CHECK(table.size() == 183);
        CHECK(registry.options().size() == 183);
        std::set<std::string_view> names;
        std::map<std::string_view, size_t> ownerCounts;
        for (const FlagCase& row : table) {
            CHECK_MSG(names.insert(row.name).second, row.name);
            ++ownerCounts[row.owner];
            const Cli::CliOption* option = registry.find(row.name);
            CHECK_MSG(option != nullptr, row.name);
            CHECK_MSG(option->name == row.name, row.name);
            CHECK_MSG(option->owner == row.owner, row.name);
            CHECK_MSG(option->arity == (row.missingMessage.empty() ? 0 : 1), row.name);

            // Accepted, with exactly the expected fields (and implications) set.
            CombinedConfig expected{};
            row.expect(expected);
            const Args args = acceptedArgs(row);
            const std::string actual = newOutcome(args);
            CHECK_MSG(actual == "OK:" + describe(expected), joined(args) << "\n    " << actual);
            // A switch must not be a no-op on the default config (except the
            // validation switch that matches the build default).
            if (row.name != "--validation" && row.name != "--no-validation") {
                CHECK_MSG(describe(expected) != describe(CombinedConfig{}), row.name);
            }

            if (!row.missingMessage.empty()) {
                const Args missing{ row.name };
                CHECK_MSG(newOutcome(missing) == error(row.missingMessage),
                    row.name << ": " << newOutcome(missing));
                CHECK_MSG(option->missingValueMessage == row.missingMessage, row.name);
            }
            for (const InvalidValue& invalid : row.invalid) {
                Args bad{ row.name, invalid.value };
                bad.insert(bad.end(), row.context.begin(), row.context.end());
                CHECK_MSG(newOutcome(bad) == error(invalid.message),
                    joined(bad) << ": " << newOutcome(bad));
            }
        }
        for (const Cli::CliOption& option : registry.options()) {
            CHECK_MSG(names.contains(option.name), option.name);
        }
        CHECK(newOutcome({ "--qualification-scripted-changes", "hitch.json" }) ==
            error("--qualification-scripted-changes requires --profile-cpu-output"));
        // M9 G6c: one capture mode at a time, each paired with a directory;
        // the hold frame needs a benchmark.
        CHECK(newOutcome({ "--capture-frame", "1", "--capture-frames", "1:2",
                  "--capture-directory", "out/cap" }) ==
            error("--capture-frame and --capture-frames are mutually exclusive"));
        CHECK(newOutcome({ "--capture-frames", "1:2" }) ==
            error("--capture-frames and --capture-directory must be specified together"));
        CHECK(newOutcome({ "--capture-directory", "out/cap" }) ==
            error("--capture-frame and --capture-directory must be specified together"));
        {
            CombinedConfig sequence{};
            sequence.captureFrameRange = CaptureFrameRange{ 0, 3, 1 };
            sequence.captureDirectory = "out/cap";
            sequence.requireCaptureSignal = true;
            CHECK(newOutcome({ "--capture-frames", "0:3", "--capture-directory", "out/cap",
                      "--require-capture-signal" }) == "OK:" + describe(sequence));
        }
        {
            // M9c C2: HDR screenshot files need an HDR final-output capture;
            // the PFM alone needs nothing.
            const Args hdrCapture{ "--capture-frame", "0", "--capture-directory", "out/cap",
                "--capture-point", "final-output", "--output-transport", "hdr10" };
            CombinedConfig hdr10{};
            hdr10.captureFrameIndex = 0;
            hdr10.captureDirectory = "out/cap";
            hdr10.capturePoint = FrameCapturePoint::FinalOutput;
            hdr10.outputTransport = Color::OutputTransport::Hdr10Pq;
            hdr10.captureImageFormats = { CaptureImageFormat::Pfm, CaptureImageFormat::PngPq };
            Args accepted{ "--capture-format", "png-pq" };
            accepted.insert(accepted.end(), hdrCapture.begin(), hdrCapture.end());
            CHECK(newOutcome(accepted) == "OK:" + describe(hdr10));
            CHECK(newOutcome({ "--capture-format", "pfm" }) == "OK:" + describe(CombinedConfig{}));
            CHECK(newOutcome({ "--capture-format", "jxr" }) == error(kCaptureFormatHdrMessage));
            CHECK(newOutcome({ "--capture-format", "png-pq", "--capture-frame", "0",
                      "--capture-directory", "out/cap", "--output-transport", "scrgb" }) ==
                error(kCaptureFormatHdrMessage));
            CHECK(newOutcome({ "--capture-format", "jxr", "--capture-frame", "0",
                      "--capture-directory", "out/cap", "--capture-point", "final-output" }) ==
                error(kCaptureFormatHdrMessage));
            CombinedConfig automatic = hdr10;
            automatic.outputTransport = Color::OutputTransport::Automatic;
            automatic.captureImageFormats = { CaptureImageFormat::Pfm,
                CaptureImageFormat::JpegXrScRgb };
            CHECK(newOutcome({ "--capture-format", "jxr", "--capture-frame", "0",
                      "--capture-directory", "out/cap", "--capture-point", "final-output",
                      "--output-transport", "auto" }) == "OK:" + describe(automatic));
        }
        CHECK(newOutcome({ "--require-capture-signal" }) ==
            error("--require-capture-signal requires a capture request"));
        CHECK(newOutcome({ "--benchmark-hold-frame", "5" }) ==
            error("--benchmark-hold-frame requires --benchmark"));
        CHECK(newOutcome({ "--benchmark-model-artifact", "a.irartifact" }) ==
            error("--benchmark-model-artifact requires --benchmark"));
        {
            // M7C P1: every value is kept, in order.
            CombinedConfig models{};
            models.benchmarkId = "m7c_pc3";
            models.benchmarkModelArtifacts = { "a.irartifact", "b.irartifact" };
            CHECK(newOutcome({ "--benchmark", "m7c_pc3", "--benchmark-model-artifact",
                      "a.irartifact", "--benchmark-model-artifact", "b.irartifact" }) ==
                "OK:" + describe(models));
        }
        {
            // --upload-queue: every value, the last one wins.
            CombinedConfig legacy{};
            legacy.uploadQueue = UploadQueueMode::LegacyBlocking;
            CHECK(newOutcome({ "--upload-queue", "legacy-blocking" }) ==
                "OK:" + describe(legacy));
            CHECK(newOutcome({ "--upload-queue", "legacy-blocking", "--upload-queue", "auto" }) ==
                "OK:" + describe(CombinedConfig{}));
        }
        {
            // --pipeline-cache off disables the cache; a later path re-enables it.
            CombinedConfig off{};
            off.pipelineCacheEnabled = false;
            CHECK(newOutcome({ "--pipeline-cache", "off" }) == "OK:" + describe(off));
            CombinedConfig path{};
            path.pipelineCacheDirectory = "cache";
            CHECK(newOutcome({ "--pipeline-cache", "off", "--pipeline-cache", "cache" }) ==
                "OK:" + describe(path));
        }
        CHECK(ownerCounts[R] == 15);
        CHECK(ownerCounts[E] == 4);
        CHECK(ownerCounts[G] == 102);
        CHECK(ownerCounts[Q] == 62);
        std::cout << "  owners: runtime " << ownerCounts[R] << ", editor " << ownerCounts[E]
                  << ", renderer " << ownerCounts[G] << ", qualification "
                  << ownerCounts[Q] << '\n';
        return true;
    }

    bool testAliasesAndRemovedFlags() {
        CHECK(newOutcome({ "-h" }) == newOutcome({ "--help" }));
        CHECK(parseApplicationConfig(Args{ "-h" }).showHelp);
        for (const std::string_view removed : {
                 std::string_view("--developer-legacy-transparency"),
                 std::string_view("--render-graph"),
                 std::string_view("--render-graph-shadow"),
                 std::string_view("--canonical-materials"),
                 std::string_view("--material-descriptors"),
                 std::string_view("--experimental-virtual-shadow-resources"),
                 std::string_view("--virtual-shadow-depth-qualification-oracle") }) {
            const Args args{ removed };
            CHECK_MSG(newOutcome(args) == error("Unknown option: " + std::string(removed)),
                removed);
        }
        CHECK(engineUsage().find("--developer-legacy-transparency") == std::string::npos);
        return true;
    }

    std::string normalizeWhitespace(std::string_view text) {
        std::string result;
        bool space = false;
        for (const char ch : text) {
            if (ch == ' ' || ch == '\t') {
                space = true;
                continue;
            }
            if (space && !result.empty() && result.back() != '\n') result += ' ';
            space = false;
            result += ch;
        }
        return result;
    }

    std::vector<std::string> optionLines(const std::string& usage) {
        std::vector<std::string> lines;
        std::istringstream stream(usage);
        for (std::string line; std::getline(stream, line);) {
            if (line.starts_with("  -")) lines.push_back(normalizeWhitespace(line));
        }
        return lines;
    }

    bool testUsageParity() {
        const std::string usage = engineUsage();
        CHECK(usage.starts_with("Usage: IridiumEngine [options]\n"));
        CHECK(optionLines(usage).size() == 183);
        // Groups appear in owner order: runtime, editor, renderer, qualification.
        const size_t runtime = usage.find("runtime options:");
        const size_t editor = usage.find("editor options:");
        const size_t renderer = usage.find("renderer options:");
        const size_t qualification = usage.find("qualification options:");
        CHECK(runtime != std::string::npos && runtime < editor && editor < renderer &&
            renderer < qualification && qualification != std::string::npos);
        CHECK(usage.find("--benchmark ID") > qualification);
        CHECK(usage.find("--window-size WIDTHxHEIGHT") < editor);
        return true;
    }

    bool testRegistryWithoutQualification() {
        ApplicationConfig config{};
        Cli::CliOptionRegistry registry;
        AppCli::registerRuntimeOptions(registry, config);
        AppCli::registerEditorOptions(registry, config);
        AppCli::registerRendererOptions(registry, config);
        CHECK(registry.options().size() == 121);
        try {
            registry.parse(Args{ "--benchmark", "material_lab_v1" });
            CHECK(false);
        }
        catch (const std::invalid_argument& error) {
            CHECK(std::string_view(error.what()) == "Unknown option: --benchmark");
        }
        for (const FlagCase& row : flagTable()) {
            CHECK_MSG((registry.find(row.name) == nullptr) == (row.owner == Q), row.name);
        }
        CHECK(registry.usage().find("--benchmark") == std::string::npos);
        CHECK(registry.usage().find("qualification options:") == std::string::npos);
        // parseApplicationConfig/applicationUsage are this OFF-shaped registry.
        CHECK(newOutcome(Args{ "--benchmark", "material_lab_v1" }).starts_with("OK:"));
        try {
            (void)parseApplicationConfig(Args{ "--benchmark", "material_lab_v1" });
            CHECK(false);
        }
        catch (const std::invalid_argument& error) {
            CHECK(std::string_view(error.what()) == "Unknown option: --benchmark");
        }
        CHECK(applicationUsage().find("--benchmark") == std::string::npos);
        CHECK(applicationUsage().find("--frame-limit COUNT") != std::string::npos);
        // Non-qualification flags and their checks still work.
        ApplicationConfig accepted{};
        Cli::CliOptionRegistry partial;
        AppCli::registerRuntimeOptions(partial, accepted);
        AppCli::registerEditorOptions(partial, accepted);
        AppCli::registerRendererOptions(partial, accepted);
        partial.parse(Args{ "--frame-limit", "3", "--output-transport", "scrgb" });
        CHECK(accepted.frameLimit == 3);
        CHECK(accepted.outputTransport == Color::OutputTransport::ScRgb);
        try {
            ApplicationConfig rejected{};
            Cli::CliOptionRegistry hdr;
            AppCli::registerRendererOptions(hdr, rejected);
            hdr.parse(Args{ "--output-transport", "scrgb", "--output-operator", "legacy" });
            CHECK(false);
        }
        catch (const std::invalid_argument& error) {
            CHECK(std::string_view(error.what()) ==
                "HDR output transports require a baked output operator (not legacy or identity)");
        }
        // M9c C4: Iridium Neutral bakes the output LUT, so HDR transports accept it.
        ApplicationConfig neutral{};
        Cli::CliOptionRegistry neutralHdr;
        AppCli::registerRendererOptions(neutralHdr, neutral);
        neutralHdr.parse(Args{ "--output-transport", "hdr10", "--output-operator", "neutral" });
        CHECK(neutral.outputOperator == OutputTransformOperator::IridiumNeutral);
        return true;
    }

} // namespace

int main() {
    struct TestCase {
        const char* name;
        bool (*run)();
    };

    constexpr TestCase tests[] = {
        { "Per-flag table (98 flags)", testFlagTable },
        { "Aliases and removed flags", testAliasesAndRemovedFlags },
        { "Usage parity", testUsageParity },
        { "Registry without qualification", testRegistryWithoutQualification },
    };

    size_t failures = 0;
    for (const TestCase& test : tests) {
        try {
            if (test.run()) {
                std::cout << "[PASS] " << test.name << '\n';
            }
            else {
                ++failures;
                std::cerr << "[FAIL] " << test.name << '\n';
            }
        }
        catch (const std::exception& exception) {
            ++failures;
            std::cerr << "[FAIL] " << test.name << ": " << exception.what() << '\n';
        }
    }

    constexpr size_t testCount = sizeof(tests) / sizeof(tests[0]);
    std::cout << testCount - failures << '/' << testCount << " tests passed\n";
    return failures == 0 ? 0 : 1;
}
