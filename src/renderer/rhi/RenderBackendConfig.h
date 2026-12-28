#pragma once

#include "renderer/color/OutputTransformConfig.h"
#include "renderer/rhi/GBufferLayout.h"
#include "renderer/rhi/GeometryPath.h"
#include "renderer/rhi/OpaquePath.h"
#include "renderer/rhi/ShadowSettings.h"
#include "renderer/rhi/ReflectionProbeSettings.h"
#include "renderer/rhi/VirtualShadowMap.h"

#include <array>
#include <cstdint>
#include <filesystem>

namespace Iridium {

    class CpuProfiler;

    // M7R R4d (--upload-queue): where resource uploads run.
    //   Auto: fresh resources on the device's upload queue (a dedicated
    //     transfer or graphics-free compute family, with queue-family
    //     ownership transfers), the rest on graphics; frames wait on the
    //     upload timeline instead of the CPU.
    //   Graphics: the same asynchronous path on the graphics queue only.
    //   LegacyBlocking: the pre-R4d path (graphics submit and a fence wait in
    //     every flush, one staging allocation per upload).
    enum class UploadQueueMode : uint8_t {
        Auto,
        Graphics,
        LegacyBlocking,
    };

    // M9.2 anti-aliasing of the main view. None keeps the M7R single-frame
    // image (the frozen-set route); Taa resolves native temporal AA (1:1).
    enum class AntiAliasingMode : uint8_t {
        None,
        Taa,
    };

    // M9.2 native TAA parameters (taa_resolve.comp). Defaults are the best
    // measured against the 64-sample references, held and in motion (M9 plan,
    // TAA tuning s2-s8 and the motion sweeps).
    struct TemporalAntiAliasingTuning {
        float minimumHistoryWeight = 0.70f;
        float maximumHistoryWeight = 0.97f;
        float motionPixelsForMinimum = 2.0f;
        float varianceGamma = 1.0f;
        float reconstructionSharpness = 6.0f;
        // Clip half-width for still pixels (blended toward varianceGamma
        // as motion grows to one pixel).
        float staticVarianceGamma = 3.0f;
        // History weight of still pixels (0: the moving-content rule).
        float stillHistoryWeight = 0.97f;
        // M9.3: the lowest history weight of fully reactive pixels (covered
        // by transparency; see the reactive mask in TemporalUpscaleInputs.h):
        // the floor of their luma rule and the cap where coverage changed.
        // Not part of --taa-settings: its seven numbers keep this default.
        float reactiveHistoryWeight = 0.2f;

        friend bool operator==(const TemporalAntiAliasingTuning&,
            const TemporalAntiAliasingTuning&) = default;
    };

    // M9.5 exposure of the main view. Manual keeps today's output (the
    // manual EV; the frozen-set and fixture route); Auto meters the resolved
    // scene colour on the GPU and adapts, with the manual EV as compensation.
    enum class ExposureMode : uint8_t {
        Manual,
        Auto,
    };

    // M9.5 auto-exposure parameters (exposure_histogram.comp,
    // exposure_adapt.comp). EV100 is scene luminance in photometric units
    // (scene-linear / PhotometricToSceneScale) at ISO 100, K = 12.5.
    // How the adapted exposure approaches the metered target.
    // Exponential: each second closes 1 - e^(-speed) of the remaining gap in
    // EV (fast for large changes, easing in near the target; Unreal-like).
    // Linear: moves at most `speed` EV per second, then stops (M9.5).
    enum class ExposureAdaptation : uint8_t { Exponential, Linear };

    struct AutoExposureSettings {
        // The 128 log2-luminance histogram bins span this range.
        float histogramMinEv100 = -10.0f;
        float histogramMaxEv100 = 20.0f;
        // The metered luminance is the mean of the bins between these
        // fractions of the (weighted) pixel count.
        float lowPercentile = 0.10f;
        float highPercentile = 0.90f;
        // The adapted EV100 never leaves [minimumEv100, maximumEv100].
        float minimumEv100 = -10.0f;
        float maximumEv100 = 20.0f;
        // Toward a brighter scene (up) and a darker one (down), over the view's
        // own time: per-second rates (Exponential) or EV per second (Linear).
        float speedUpEvPerSecond = 2.0f;
        float speedDownEvPerSecond = 1.0f;
        // 0 meters every pixel equally; 1 weights the centre up to 16x.
        float centreWeight = 0.0f;
        ExposureAdaptation adaptation = ExposureAdaptation::Exponential;
        // Exponential only: the fastest EV per second (0: no limit).
        float maximumEvPerSecond = 0.0f;
        // M9d D7: 0 meters luminance; 1 meters perceived brightness, in which a
        // saturated colour counts for more than a grey of the same luminance
        // (renderer/color/PerceivedBrightness.h). Between: factor^value.
        float perceivedBrightness = 0.0f;

        friend bool operator==(const AutoExposureSettings&,
            const AutoExposureSettings&) = default;
    };

    // M9.4 bloom (bloom.comp, output.frag). A dual-filter chain over the
    // resolved scene colour from half resolution down, composited before
    // exposure and the output transform. With no threshold the composite is
    // energy-conserving: colour = lerp(scene, bloom, intensity), so bloom
    // only redistributes light. A threshold selects the energy above it
    // (soft knee) and adds it: colour = scene + intensity * bloom.
    enum class BloomKarisMode : uint8_t { Auto, Off, On };

    struct BloomSettings {
        // Off in the backend; the application default is on (M9.7).
        bool enabled = false;
        // The share of light scattered into the bloom (0..1).
        float intensity = 0.04f;
        // Threshold in *exposed* units (after exposure, before the output
        // transform; 1 is roughly diffuse white), so one value means the
        // same visible brightness with auto-exposure. 0 disables it.
        float threshold = 0.0f;
        // Soft-knee half-width around the threshold (exposed units).
        float knee = 0.0f;
        // Falloff from the finest chain level to the coarsest: level i
        // weighs radius^i (normalised, energy-conserving). 1 weighs every
        // level equally (a wide haze); lower values give a tight core with a
        // falling tail, like a lens point-spread function.
        float radius = 0.6f;
        // Linear AP1 tint of the scattered light.
        std::array<float, 3> tint{ 1.0f, 1.0f, 1.0f };
        // Chain levels from half resolution (1..8; clamped to the extent).
        uint32_t levels = 6u;
        // Karis (1 / (1 + luma)) box weights on the first downsample. They
        // keep aliased sub-pixel highlights from flickering in the chain but
        // remove part of their energy. Measured share of the scene's energy
        // the chain keeps (M9.4): TF-hdr 63% with them, 99.9% without;
        // TF-static and TF-emissive 99.0% with, 99.7-99.8% without. Auto
        // (owner decision, 2026-10-06): off with TAA, which already stabilises
        // sub-pixel highlights, so bloom keeps their energy; on without it.
        BloomKarisMode karis = BloomKarisMode::Auto;

        friend bool operator==(const BloomSettings&, const BloomSettings&) = default;
    };

    // M9c C7: motion blur (off by default, M9c goal 6). The blur half-length is the
    // surface's screen motion over the shutter interval: velocity x shutter / 2, where
    // the shutter is the physical camera's (shutter time / frame time, when its true
    // settings drive motion blur) or shutterAngleDegrees / 360 otherwise (a
    // frame-rate-independent look), times strength.
    // M9c C7c: Full is the C7b reconstruction everywhere; Optimized takes a fast path
    // where the neighbourhood moves as one and sets the tap count by blur length.
    enum class MotionBlurQuality : uint8_t { Full, Optimized };

    struct MotionBlurSettings {
        bool enabled = false;
        float strength = 1.0f;               // 0..2
        float shutterAngleDegrees = 180.0f;  // 0..360 (180: the film standard)
        // The longest blur half-length in pixels at the render extent; also the tile
        // size of the reconstruction (graph-shaping). 8..128.
        uint32_t maxRadiusPixels = 32u;
        uint32_t samples = 16u;              // gather taps per pixel, 4..64
        // M9c C7b (D-C7a): run before the TAA resolve (graph-shaping; only with TAA).
        // TAA then integrates the blur's sampling noise, which varies per frame there.
        bool beforeTemporalAa = false;
        // Gate 3 (owner, 2026-12-16): Optimized is the default; Full for stills and capture.
        MotionBlurQuality quality = MotionBlurQuality::Optimized;

        friend bool operator==(const MotionBlurSettings&, const MotionBlurSettings&) = default;
    };

    // M9c C7: this frame's physical shutter, when the active camera's true settings
    // drive motion blur (inactive: the project shutter angle applies).
    struct PhysicalMotionBlurInputs {
        bool active = false;
        float shutterSeconds = 1.0f / 60.0f;
        float strength = 1.0f;   // the camera's motion-blur strength
    };

    // M9c C8: depth of field (off by default, M9c goal 6). The circle of confusion comes
    // from the view camera's true settings (thin lens: aperture, focal length from the
    // projection, focus distance) when they drive depth of field; without them there is
    // no blur. The project strength scales it on top of the camera's.
    // M9c C8c: Full gathers every pixel at full resolution; Optimized gathers strongly
    // defocused pixels (radius at least DepthOfFieldHalfResolutionRadius) at half
    // resolution and upsamples them by circle of confusion, keeping sharp and lightly
    // blurred pixels (and sharp surfaces under foreground bleed) at full resolution.
    enum class DepthOfFieldQuality : uint8_t { Full, Optimized };

    struct DepthOfFieldSettings {
        bool enabled = false;
        float strength = 1.0f;              // 0..2, scales the circle of confusion
        // The largest blur radius in pixels at the render extent (clamp); also the tile
        // size of the gather (graph-shaping). 8..128.
        uint32_t maxRadiusPixels = 32u;
        // Gather rings: 1 + 4 R (R + 1) taps over the neighbourhood's largest circle of
        // confusion. 2..16.
        uint32_t rings = 8u;
        // M9c C8b (D-C8a, measured): run on the scene colour before the TAA resolve
        // (graph-shaping; only with TAA). The tap pattern then varies per pixel and frame
        // for TAA to integrate, sub-pixel highlights reach the gather before TAA can lose
        // their energy, and the resolve keeps still defocused history (taa_resolve
        // defocus variant). After TAA remains an option.
        bool beforeTemporalAa = true;
        // M9c C8c (graph-shaping: Optimized adds the half-resolution gather).
        // Gate 3 (owner, 2026-12-16): Optimized is the default; Full for stills and capture.
        DepthOfFieldQuality quality = DepthOfFieldQuality::Optimized;

        friend bool operator==(const DepthOfFieldSettings&, const DepthOfFieldSettings&) = default;
    };

    // M9c C8: this frame's lens, when the active camera's true settings drive depth of
    // field (inactive: no depth of field).
    struct PhysicalDepthOfFieldInputs {
        bool active = false;
        float fNumber = 2.8f;
        float focusDistanceMeters = 10.0f;
        float sensorHeightMm = 24.0f;
        int32_t apertureBlades = 7;        // fewer than 3: a circular aperture
        float bladeCurvature = 0.0f;       // 0 straight blades, 1 circular
        float bladeRotationDegrees = 0.0f;
        float strength = 1.0f;             // the camera's depth-of-field strength
    };

    // M9c C9: lens effects in the output transform (all off by default; each has its
    // own switch and strength). They run in a variant of the output shader that is
    // used only while one is active, so the default output is unchanged.
    // - Stylistic vignette: exp2(-intensity * r^falloff), r = 1 at the frame corner;
    //   roundness 1 is circular, 0 follows the frame's aspect. (The natural vignette
    //   follows the camera's true settings: PhysicalLensInputs.)
    // - Lateral chromatic aberration: `samples` taps across the visible spectrum, each
    //   sampling the scene magnified about the centre by its wavelength; the spectral
    //   weights are normalised per channel, so neutral colours stay neutral. Strength
    //   1 moves the spectrum's ends by 0.6% of the half-diagonal at the corner.
    // - Film grain: scene-referred, after exposure and before the grade and operator;
    //   a log-exposure perturbation with a standard deviation of intensity * 0.5 stops
    //   (mean exposure preserved), fading toward the highlights by `response`
    //   (sigma / (1 + response * luminance / 0.18)), deterministic per frame. Size is
    //   the grain cell in pixels at 1080 lines (it scales with the output height);
    //   colour blends monochrome (0) to independent channels (1).
    // - Lens flare (C9b; graph-shaping: post.lens-flare, which needs the bloom chain and
    //   declares it when bloom is off): ghosts, i.e. images of the scene reflected
    //   between lens surfaces, mirrored through the optical centre at fixed
    //   magnifications, each spread over the aperture's shape; plus a diffraction
    //   starburst along the normals of the aperture's blades (N spikes for even N, 2N
    //   for odd). Both carry a fixed share of the light above the threshold (exposed
    //   units, as bloom's; 0 takes all light, the lens's veiling glare), scaled by
    //   intensity and starburst. The aperture is the camera's when its true settings
    //   are on, else these blades and rotation.
    struct LensEffectsSettings {
        bool vignette = false;
        float vignetteIntensity = 1.0f;      // stops at the corner, 0..4
        float vignetteFalloff = 2.5f;        // 0.5..8
        float vignetteRoundness = 1.0f;      // 0..1
        bool chromaticAberration = false;
        float chromaticAberrationStrength = 0.5f;   // 0..2
        uint32_t chromaticAberrationSamples = 5u;   // 3..16
        bool filmGrain = false;
        float grainIntensity = 0.3f;         // 0..1
        float grainSize = 1.0f;              // 0.5..8
        float grainColour = 0.25f;           // 0..1
        float grainResponse = 0.5f;          // 0..2
        bool flare = false;
        float flareIntensity = 1.0f;         // 0..4
        float flareThreshold = 2.0f;         // exposed units, 0..64 (0: all light)
        uint32_t flareGhosts = 6u;           // 0..8
        float flareGhostSize = 1.0f;         // 0.25..4
        float flareStarburst = 1.0f;         // 0..4 (0: none)
        float flareStarburstLength = 1.0f;   // 0.25..4
        int32_t flareBlades = 7;             // 0..16 (fewer than 3: round, no spikes)
        float flareBladeRotationDegrees = 0.0f;

        friend bool operator==(const LensEffectsSettings&, const LensEffectsSettings&) = default;
    };

    // M9c C9: this frame's natural vignette, when the active camera's true settings
    // drive it (inactive: none). cos^4 of the field angle times the optical (cat's-eye)
    // vignetting of the aperture, raised to the camera's strength.
    struct PhysicalLensInputs {
        bool vignette = false;
        float vignetteStrength = 1.0f;
        float fNumber = 2.8f;
        // M9c C9b: the camera's aperture shape for the flare (when its true settings
        // are on, whatever it drives).
        bool aperture = false;
        int32_t apertureBlades = 7;
        float bladeCurvature = 0.0f;
        float bladeRotationDegrees = 0.0f;
    };

    struct RenderBackendConfig {
        bool enableValidation = false;
        // Adds Khronos synchronization validation when enableValidation is set.
        bool enableSynchronizationValidation = false;
        // Directory of the persisted pipeline cache (<vendor>-<device>.ircache,
        // M7R R4c.4). Empty: no pipeline cache.
        std::filesystem::path pipelineCacheDirectory;
        // M7.6 build-only qualification: no history consumption or occlusion rejection.
        bool experimentalDepthPyramid = false;
        // M7.8 live depth-demand qualification; virtual raster/sampling stay off.
        bool experimentalVirtualShadowResources = false;
        VirtualShadowResourceConfig virtualShadowResources{};
        // Qualification-only previous-frame query dispatch; never rejects draws.
        bool experimentalDepthOcclusionQuery = false;
        // Explicit M7.6 experiment: consume qualified GPU results in compaction.
        bool experimentalDepthOcclusionRejection = false;
        // M7R R4b: transient render-graph images whose lifetimes never overlap
        // share memory (--render-graph-aliasing on|off; on since R4b.6, the
        // switch is kept until R6).
        bool renderGraphAliasing = true;
        UploadQueueMode uploadQueue = UploadQueueMode::Auto;
        // M7.10.D GPU crash diagnostics: per-pass GPU breadcrumbs, when the
        // device supports them (--gpu-crash-checkpoints on|off). Device-loss
        // reports are written to deviceLostReportDirectory (empty: stderr
        // only).
        bool gpuCrashCheckpoints = true;
        std::filesystem::path deviceLostReportDirectory;
        AntiAliasingMode antiAliasing = AntiAliasingMode::None;
        TemporalAntiAliasingTuning taaTuning{};
        // M9.5: Manual until admission (M9.7); Auto adds the exposure passes.
        ExposureMode exposureMode = ExposureMode::Manual;
        AutoExposureSettings autoExposure{};
        // M9.4: off until admission; enabled adds post.bloom.
        BloomSettings bloom{};
        // M9c C7: off by default; enabled adds post.motion-blur.
        MotionBlurSettings motionBlur{};
        // M9c C8: off by default; enabled adds post.depth-of-field.
        DepthOfFieldSettings depthOfField{};
        // M9c C9: off by default.
        LensEffectsSettings lensEffects{};
        // M7-AF: anisotropic filtering level of material textures (1 = off,
        // the M7R route; powers of two up to 16, clamped to the device).
        uint32_t textureAnisotropy = 1;
        CpuProfiler* cpuProfiler = nullptr;
        bool enableGpuProfiling = false;
        bool enableTransparentPipelineStatistics = false;
        // Legacy qualification umbrella: direct GBuffer draws with no main-view
        // frustum rejection, plus conventional shadows and probe capture.
        bool forceDirectGBufferReference = false;
        // Qualification route: conventional directional, spot, and point
        // shadow submission while the main view and probe capture remain on
        // their independently selected routes.
        bool forceDirectShadowReference = false;
        // Independent shadow-map density policy. Zero pins shadow maps to LOD0.
        float experimentalShadowLodErrorTexels = 0.0f;
        uint32_t shadowLodMaximumLevel = 15u;
        // Zero disables experimental main-GBuffer LOD selection and history.
        float experimentalGpuLodErrorPixels = 0.0f;
        uint32_t gpuLodMaximumLevel = 15u;
        float gpuLodHysteresisFraction = 0.15f;
        // Independent, face-invariant radial LOD policy for reflection captures.
        // Zero pins probe captures to LOD0.
        float experimentalProbeLodErrorPixels = 0.0f;
        uint32_t probeLodMaximumLevel = 15u;
        uint64_t weightedOitOrderSeed = 0;
        GBufferLayout gBufferLayout = GBufferLayout::CanonicalReference;
        // M7.11: standard opaque surfaces through the G-buffer raster or the
        // visibility raster plus resolve (Auto: visibility when supported).
        OpaquePath opaquePath = OpaquePath::Auto;
        // M8: cluster DAG geometry through mesh shaders, or indexed draws only.
        GeometryPath geometryPath = GeometryPath::Indexed;
        // The virtualized path's level-of-detail cut, in pixels of error.
        float geometryErrorPixels = 1.0f;
        // Two-pass occlusion culling of clusters (virtualized path).
        bool geometryOcclusion = true;
        // Hierarchical cluster selection; off tests every cluster (reference).
        bool geometryTraversal = true;
        // Clustered primitives cast directional shadows as per-cascade clusters;
        // off draws them at full detail through the indexed caster path.
        bool geometryShadowCasters = true;
        // The cluster casters' level-of-detail cut, in shadow texels of error.
        float geometryShadowErrorTexels = 1.0f;
        // M8.6 (ADR-0019): clusters of small triangles are rasterized in
        // compute and merged into the visibility payload; off draws every
        // cluster through mesh shaders.
        bool geometrySoftwareRaster = false;
        // M8.7 candidate: opaque cluster casters of small triangles are
        // rasterized in compute into directional shadow cascades.
        bool geometryShadowSoftwareRaster = false;
        // M8.8 candidate (ADR-0006 decision point 5): on the visibility path
        // the lighting pass shades from the visibility payload and the
        // G-buffer resolve is skipped, on frames with no other opaque writer.
        bool fusedOpaqueLighting = false;
        // M8.8 candidate (ADR-0020, proposed): shaders that fetch vertices by
        // address read a compact 36-byte copy of the vertex stream.
        bool compactVertexFetch = false;
        // M8.5a: the GPU cullers' draw-count bins live in device-local memory
        // and are copied back for telemetry (--indirect-count-memory device).
        bool indirectCountsDeviceLocal = false;
        // M8.5b: two-pass occlusion culling of indexed (non-cluster) opaque
        // geometry on the visibility path (--indexed-occlusion on).
        bool indexedOcclusion = false;
        // A cluster takes the software path when its triangles are about this
        // many pixels across or smaller.
        float geometrySoftwareTrianglePixels = 4.0f;
        // Colours every opaque triangle in the visibility resolve (both paths).
        bool geometryTriangleDebug = false;
        uint32_t clusterTileSize = 32;
        uint32_t clusterDepthSlices = 24;
        uint32_t directionalShadowResolution = 4096;
        uint32_t spotShadowAtlasResolution = 8192;
        uint32_t pointShadowPool256Capacity = kPointShadowPool256Capacity;
        uint32_t pointShadowPool512Capacity = kPointShadowPool512Capacity;
        uint32_t pointShadowPool1024Capacity = kPointShadowPool1024Capacity;
        ProjectReflectionProbeSettings reflectionProbeSettings{};
        double manualExposureEv = 0.0;
        OutputTransformOperator outputOperator = OutputTransformOperator::Aces2;
		Color::OutputTransport outputTransport = Color::OutputTransport::SdrSrgb;
        double paperWhiteNits = 203.0;
        double peakNits = 1000.0;
    };

} // namespace Iridium
