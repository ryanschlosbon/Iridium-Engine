#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <optional>
#include "app/DisplayCalibration.h"
#include "app/OutputLutSettings.h"
#include "renderer/color/ColorGrade.h"
#include "renderer/color/DisplayAdaptation.h"
#include "renderer/color/Spectral.h"
#include "core/types/AssetGuid.h"
#include "editor/EditorPreferences.h"
#include "renderer/rhi/DisplayCalibrationPattern.h"
#include "renderer/rhi/RenderDebugView.h"
#include "renderer/rhi/GBufferLayout.h"
#include "renderer/rhi/GeometryPath.h"
#include "renderer/rhi/OpaquePath.h"
#include "renderer/rhi/RenderBackendConfig.h"
#include "renderer/rhi/ReflectionProbeSettings.h"
#include "renderer/rhi/ShadowSettings.h"
#include "renderer/rhi/TextureFilteringSettings.h"
#include "renderer/color/OutputTransformConfig.h"
#include "material/TransparencyPolicy.h"

namespace Iridium {

    struct ApplicationConfig {
#if defined(NDEBUG)
        bool enableValidation = false;
#else
        bool enableValidation = true;
#endif
        // Khronos synchronization validation (implies enableValidation; M7R R3).
        bool enableSynchronizationValidation = false;
        bool enableCpuProfiling = false;
        bool enableGpuProfiling = false;
        bool enableTransparentPipelineStatistics = false;
        GBufferLayout gBufferLayout = GBufferLayout::CanonicalReference;
        // M7.11: --opaque-path auto|gbuffer|visibility (auto since M7.11f).
        OpaquePath opaquePath = OpaquePath::Auto;
        // M8: --geometry-path auto|indexed|virtualized.
        GeometryPath geometryPath = GeometryPath::Auto;
        // M8b.6: --mesh-shaders on|off. Off leaves VK_EXT_mesh_shader disabled
        // (a device without it): clustered models draw through indexed.
        bool meshShaders = true;
        // M8: --geometry-error-pixels (the virtualized path's quality level)
        // and --geometry-debug triangles.
        float geometryErrorPixels = 1.0f;
        bool geometryOcclusion = true;   // --geometry-occlusion on|off
        bool geometryTraversal = true;   // --geometry-traversal on|off
        // M8b.4: --geometry-page-budget-mb. Cluster pages kept resident per
        // model, in MiB; 0 keeps everything resident (streaming off).
        uint32_t geometryPageBudgetMiB = 0;
        bool geometryShadowCasters = true;   // --geometry-shadow-casters on|off
        bool geometryShadowOneSided = true;   // --geometry-shadow-one-sided on|off
        float geometryShadowErrorTexels = 1.0f;   // --geometry-shadow-error-texels
        bool geometrySoftwareRaster = true;   // --geometry-raster mesh|hybrid
        bool geometryShadowSoftwareRaster = false;   // --geometry-shadow-raster mesh|hybrid
        bool indexedOcclusion = false;   // --indexed-occlusion on|off
        float geometrySoftwareTrianglePixels = 4.0f;   // --geometry-raster-pixels
        GeometryDebugView geometryDebug = GeometryDebugView::Off;
        uint32_t geometryFreezeCullingFrame = 0;   // --geometry-freeze-culling-frame
        bool showHelp = false;
        bool windowVisible = true;
        bool windowDecorated = true;
        // --window-monitor: place a visible window at a monitor's origin, named
        // by its GLFW index (0 = primary) or part of its name (case-insensitive;
        // stable when another display leaves the desktop). Empty keeps the
        // system placement.
        std::string windowMonitor;
        bool showProfiler = false;
        bool showMaterialDiagnostics = false;
        float experimentalShadowLodErrorTexels = 0.0f;
        uint32_t shadowLodMaximumLevel = 15u;
        float experimentalGpuLodErrorPixels = 0.0f;
        uint32_t gpuLodMaximumLevel = 15u;
        float gpuLodHysteresisFraction = 0.15f;
        float experimentalProbeLodErrorPixels = 0.0f;
        uint32_t probeLodMaximumLevel = 15u;
        bool experimentalDepthPyramid = false;
        bool experimentalVirtualShadowResources = false;
        bool experimentalDepthOcclusionQuery = false;
        bool experimentalDepthOcclusionRejection = false;
        // M7R R4b: --render-graph-aliasing on|off (on since R4b.6; the switch
        // is kept until R6).
        bool renderGraphAliasing = true;
        // M9.8c: where the Project Settings window is persisted; empty for
        // benchmark and capture runs (nothing is loaded or saved).
        std::filesystem::path projectSettingsPath;
        // Per-machine editor preferences (frame-rate limit) and where they
        // persist; the path is empty for benchmark and capture runs, which
        // never load preferences and never limit the frame rate.
        EditorPreferences editorPreferences{};
        std::filesystem::path editorPreferencesPath;
        // M9.2: anti-aliasing (--anti-aliasing none|taa). Product default TAA
        // since M9.7 admission; measurement tools pin none (M7R route).
        AntiAliasingMode antiAliasing = AntiAliasingMode::Taa;
        // M9 G5b: sub-pixel raster jitter; unset follows anti-aliasing (on
        // with TAA).
        std::optional<bool> temporalJitter;
        // M9.2: TAA tuning for evidence runs (--taa-settings); unset fields
        // keep the defaults.
        std::optional<TemporalAntiAliasingTuning> taaTuning;
        // M9.5: exposure (--exposure manual|auto) and its evidence-run tuning
        // (--auto-exposure-settings). Auto since M9.7 (owner decision): the
        // manual EV becomes exposure compensation.
        ExposureMode exposureMode = ExposureMode::Auto;
        std::optional<AutoExposureSettings> autoExposureSettings;
        // M9.4: bloom (--bloom off|on) and its settings (--bloom-settings). On
        // since M9.7 (owner decision: subtle, 4% scatter, no threshold).
        BloomSettings bloom{ .enabled = true };
        // M9c C7: motion blur (--motion-blur off|on and its settings; project
        // setting motion_blur). Off by default (M9c goal 6).
        MotionBlurSettings motionBlur{};
        // M9c C8: depth of field (--depth-of-field off|on and its settings; project
        // setting depth_of_field). Off by default (M9c goal 6); it blurs only through
        // a camera whose true settings drive depth of field.
        DepthOfFieldSettings depthOfField{};
        // M9c C9: lens effects (--lens-* options; project setting lens_effects). All off
        // by default; the natural vignette follows the camera's true settings.
        LensEffectsSettings lensEffects{};
        // M7-AF: material texture anisotropic filtering (--texture-anisotropy
        // 1|2|4|8|16; project setting texture_filtering.anisotropy). 16x is
        // the product default; measurement tools pin 1 (the M7R route).
        uint32_t textureAnisotropy = DefaultTextureAnisotropy;
        uint32_t temporalJitterSequenceLength = 8;
        // M7R R4d: --upload-queue auto|graphics|legacy-blocking.
        UploadQueueMode uploadQueue = UploadQueueMode::Auto;
        // M7.10.D: --gpu-crash-checkpoints on|off (per-pass GPU breadcrumbs
        // for device-loss reports; on by default).
        bool gpuCrashCheckpoints = true;
        bool forceWireframe = false;
        uint32_t clusterTileSize = 32;
        uint32_t clusterDepthSlices = 24;
        ProjectShadowSettings shadowSettings{};
        ProjectReflectionProbeSettings reflectionProbeSettings{};
        double manualExposureEv = 0.0;
        // M9c owner gate 2 (2026-12-15): Iridium Neutral, gamut focus 1, is the
        // default; ACES 2 stays for interchange. The measurement route pins ACES 2.
        OutputTransformOperator outputOperator = OutputTransformOperator::IridiumNeutral;
		Color::OutputTransport outputTransport = Color::OutputTransport::SdrSrgb;
        double paperWhiteNits = 203.0;
        double peakNits = 1000.0;
        // M9c C3: the output LUT (pinned Academy or engine-generated for the
        // display) and where the HDR peak comes from.
        // Owner gate 1 (2026-12-14): the default is ACES 2 fitted to the display,
        // peak from Windows (the display's colour profile), the gamut edge smoothed.
        // The measurement route pins pinned / setting (Get-M7RRouteArgs).
        OutputLutMode outputLutMode = OutputLutMode::Generated;
        DisplayPeakSource peakSource = DisplayPeakSource::WindowsProfile;
        bool aces2AcademyExactGamutEdge = false;
        // M9c C4: Iridium Neutral's controls (used when outputOperator selects it).
        NeutralOperatorSettings neutral{};
        // M9d D4: the standard observer that turns spectra into colour (blackbody
        // lights and emission; thin film and dispersion follow). A project setting.
        Color::StandardObserver colorObserver = Color::ProductDefaultObserver;
        // M9d D5: thin-film interference (iridescence). Project settings: on or off,
        // a strength that scales every material's iridescence factor, and the
        // three-cosine tint M9d replaced, kept as a diagnostic.
        bool thinFilm = true;
        float thinFilmStrength = 1.0f;
        bool thinFilmLegacyCosine = false;
        // M9d D6: dispersion in glass (glTF KHR_materials_dispersion). Project
        // settings: on or off, a strength that scales every material's dispersion,
        // and the wavelengths looked up per pixel with and without temporal jitter.
        bool dispersion = true;
        float dispersionStrength = 1.0f;
        int dispersionSamples = 8;
        int dispersionStaticSamples = 8;
        // M9d D7: emissive balance, 0-1. Dims each emitter by how much brighter its
        // colour looks than a grey of the same luminance. 0: as authored.
        float emissiveBalance = 0.0f;
        // M9d D2: the display's black level and the room's surround. These describe
        // one machine's screen and room, so they come from the command line or the
        // per-machine calibration file, never from the project file or a volume.
        // The default is the identity; the measurement route pins it.
        Color::DisplayAdaptationSettings displayAdaptation{};
        // M9d D2b: --display-full-frame-nits (0: no cap on the reference white).
        float displayFullFrameNits = 0.0f;
        // Which display values the command line gave: each wins over the profile.
        DisplayCommandLine displayCommandLine{};
        // --display-profile: empty (choose automatically), "none", or a profile name.
        std::string displayProfile;
        // The machine's calibration. Interactive runs load display.calibration.json;
        // measurement runs load nothing unless --display-calibration-file names a file.
        DisplayCalibration displayCalibration{};
        // Where calibration edits are saved (empty: never, e.g. a file given by flag).
        std::filesystem::path displayCalibrationPath;
        // The file --display-calibration-file loaded, if any.
        std::filesystem::path displayCalibrationFile;
        // M9d D2c: --display-test-pattern draws a calibration pattern in place of
        // the output transform for the whole run (inactive by default).
        DisplayCalibrationPattern displayTestPattern{};
        // M9c C5: the project's scene-referred grade (folded into the output table).
        Color::ColorGrade grade{};
        // M9c C5c: look LUTs read straight from .cube files that grade files name
        // ("lut_file": --grade-file, --qualification-volume-grade), keyed by a GUID
        // derived from the file's bytes. Catalog LUTs load by GUID instead; these serve
        // deterministic runs, which have no catalog.
        std::map<AssetGuid, std::shared_ptr<const Color::ColorLut>> fileColorLuts;
        // M9c C5e: fold a settled volume / camera grade into the output table (no
        // per-pixel cost once settled); off keeps per-pixel evaluation throughout.
        bool volumeGradeFold = true;
        // M9c C6: final-output dither (on by default; the measurement routes pin it
        // off so byte-exact fixtures stay exact).
        OutputDitherSettings outputDither{};
        uint32_t windowWidth = 1280;
        uint32_t windowHeight = 720;
        uint64_t warmupFrameCount = 0;
        uint64_t frameLimit = 0;
        bool warmupFrameCountSpecified = false;
        bool frameLimitSpecified = false;
        RenderDebugView debugView = RenderDebugView::Final;
        // --pipeline-cache (M7R R4c.4): the persisted pipeline cache's
        // directory; empty is the user cache directory
        // (%LOCALAPPDATA%/Iridium/PipelineCache), and `off` disables it.
        std::filesystem::path pipelineCacheDirectory;
        bool pipelineCacheEnabled = true;
        std::filesystem::path cookedModelArtifact;
        std::filesystem::path cookedEnvironmentArtifact;
        std::optional<AssetGuid> editorAssetViewerGuid;
    };

    namespace Cli { class CliOptionRegistry; }

    // Parses the runtime, editor and renderer options (AppCli::
    // registerApplicationOptions). Qualification flags are registered by the
    // qualification library, which main.cpp adds to its registry only in
    // IRIDIUM_QUALIFICATION=ON builds; here they are unknown options.
    [[nodiscard]] ApplicationConfig parseApplicationConfig(
        std::span<const std::string_view> arguments);
    // "Usage: IridiumEngine [options]\n" followed by the registry's usage.
    [[nodiscard]] std::string applicationUsage(
        const Cli::CliOptionRegistry& registry);
    // Usage of the runtime, editor and renderer options.
    [[nodiscard]] std::string applicationUsage();

} // namespace Iridium
