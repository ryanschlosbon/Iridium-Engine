#include "app/ProjectSettingsFile.h"

#include "renderer/color/OutputOperator.h"
#include "utils/Sha256.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <span>
#include <system_error>

namespace Iridium {

    namespace {

        using Json = nlohmann::json;
        // 2 (M9c C4): adds "output" (operator, Iridium Neutral controls). A version 1
        // file has none and loads as ACES 2.
        constexpr int SchemaVersion = 2;

        // Reads `object[key]` into `value` when present and of a compatible
        // type; anything else keeps the current value.
        template <class T>
        void read(const Json& object, const char* key, T& value) {
            const auto found = object.find(key);
            if (found == object.end()) return;
            try {
                value = found->get<T>();
            }
            catch (const Json::exception&) {
            }
        }

        template <class Enum, size_t N>
        void readEnum(const Json& object, const char* key, Enum& value,
            const std::pair<Enum, const char*> (&names)[N]) {
            const auto found = object.find(key);
            if (found == object.end() || !found->is_string()) return;
            const std::string text = found->get<std::string>();
            for (const auto& [candidate, name] : names)
                if (text == name) value = candidate;
        }

        template <class Enum, size_t N>
        const char* enumName(Enum value, const std::pair<Enum, const char*> (&names)[N]) {
            for (const auto& [candidate, name] : names)
                if (candidate == value) return name;
            return names[0].second;
        }

        constexpr std::pair<AntiAliasingMode, const char*> AntiAliasingNames[]{
            { AntiAliasingMode::None, "none" }, { AntiAliasingMode::Taa, "taa" } };
        constexpr std::pair<OutputLutMode, const char*> OutputLutNames[]{
            { OutputLutMode::Pinned, "pinned" }, { OutputLutMode::Generated, "generated" } };
        constexpr std::pair<DisplayPeakSource, const char*> PeakSourceNames[]{
            { DisplayPeakSource::Setting, "setting" },
            { DisplayPeakSource::WindowsProfile, "windows" },
            { DisplayPeakSource::MonitorEdid, "edid" },
            { DisplayPeakSource::WindowsProfile, "display" } };   // C3 draft name
        // Only the operators that bake the output LUT persist; legacy fitted and
        // identity are launch-time diagnostics (--output-operator).
        constexpr std::pair<Color::OutputOperator, const char*> OperatorNames[]{
            { Color::OutputOperator::Aces2, "aces2" },
            { Color::OutputOperator::IridiumNeutral, "neutral" },
            { Color::OutputOperator::AgX, "agx" },
            { Color::OutputOperator::KhronosPbrNeutral, "pbr-neutral" } };
        constexpr std::pair<ExposureMode, const char*> ExposureNames[]{
            { ExposureMode::Manual, "manual" }, { ExposureMode::Auto, "auto" } };
        constexpr std::pair<ExposureAdaptation, const char*> AdaptationNames[]{
            { ExposureAdaptation::Exponential, "exponential" },
            { ExposureAdaptation::Linear, "linear" } };
        constexpr std::pair<BloomKarisMode, const char*> KarisNames[]{
            { BloomKarisMode::Auto, "auto" }, { BloomKarisMode::Off, "off" },
            { BloomKarisMode::On, "on" } };
        constexpr std::pair<ShadowFilterMode, const char*> FilterNames[]{
            { ShadowFilterMode::FixedPcf, "fixed_pcf" },
            { ShadowFilterMode::ContactHardeningPcss, "contact_hardening_pcss" } };
        constexpr std::pair<ShadowRepresentation, const char*> RepresentationNames[]{
            { ShadowRepresentation::ConventionalMap, "conventional" },
            { ShadowRepresentation::VirtualMap, "virtual" } };
        constexpr std::pair<ShadowQualityProfile, const char*> QualityNames[]{
            { ShadowQualityProfile::Low, "low" }, { ShadowQualityProfile::Medium, "medium" },
            { ShadowQualityProfile::High, "high" }, { ShadowQualityProfile::Ultra, "ultra" },
            { ShadowQualityProfile::Cinematic, "cinematic" } };

        Json taaJson(const TemporalAntiAliasingTuning& t) {
            return { { "minimum_history_weight", t.minimumHistoryWeight },
                { "maximum_history_weight", t.maximumHistoryWeight },
                { "motion_pixels_for_minimum", t.motionPixelsForMinimum },
                { "variance_gamma", t.varianceGamma },
                { "reconstruction_sharpness", t.reconstructionSharpness },
                { "still_variance_gamma", t.staticVarianceGamma },
                { "still_history_weight", t.stillHistoryWeight } };
        }
        void readTaa(const Json& j, TemporalAntiAliasingTuning& t) {
            read(j, "minimum_history_weight", t.minimumHistoryWeight);
            read(j, "maximum_history_weight", t.maximumHistoryWeight);
            read(j, "motion_pixels_for_minimum", t.motionPixelsForMinimum);
            read(j, "variance_gamma", t.varianceGamma);
            read(j, "reconstruction_sharpness", t.reconstructionSharpness);
            read(j, "still_variance_gamma", t.staticVarianceGamma);
            read(j, "still_history_weight", t.stillHistoryWeight);
        }

        Json exposureJson(const AutoExposureSettings& s) {
            return { { "adaptation", enumName(s.adaptation, AdaptationNames) },
                { "speed_up", s.speedUpEvPerSecond }, { "speed_down", s.speedDownEvPerSecond },
                { "maximum_ev_per_second", s.maximumEvPerSecond },
                { "minimum_ev100", s.minimumEv100 }, { "maximum_ev100", s.maximumEv100 },
                { "low_percentile", s.lowPercentile }, { "high_percentile", s.highPercentile },
                { "centre_weight", s.centreWeight },
                { "perceived_brightness", s.perceivedBrightness },
                { "histogram_min_ev100", s.histogramMinEv100 },
                { "histogram_max_ev100", s.histogramMaxEv100 } };
        }
        void readExposure(const Json& j, AutoExposureSettings& s) {
            readEnum(j, "adaptation", s.adaptation, AdaptationNames);
            read(j, "speed_up", s.speedUpEvPerSecond);
            read(j, "speed_down", s.speedDownEvPerSecond);
            read(j, "maximum_ev_per_second", s.maximumEvPerSecond);
            read(j, "minimum_ev100", s.minimumEv100);
            read(j, "maximum_ev100", s.maximumEv100);
            read(j, "low_percentile", s.lowPercentile);
            read(j, "high_percentile", s.highPercentile);
            read(j, "centre_weight", s.centreWeight);
            read(j, "perceived_brightness", s.perceivedBrightness);
            s.perceivedBrightness = std::isfinite(s.perceivedBrightness)
                ? std::clamp(s.perceivedBrightness, 0.0f, 1.0f) : 0.0f;
            read(j, "histogram_min_ev100", s.histogramMinEv100);
            read(j, "histogram_max_ev100", s.histogramMaxEv100);
        }

        Json bloomJson(const BloomSettings& b) {
            return { { "enabled", b.enabled }, { "intensity", b.intensity },
                { "radius", b.radius }, { "threshold", b.threshold }, { "knee", b.knee },
                { "tint", b.tint }, { "levels", b.levels },
                { "anti_firefly", enumName(b.karis, KarisNames) } };
        }
        // M9c C7.
        constexpr std::pair<MotionBlurQuality, const char*> MotionBlurQualityNames[]{
            { MotionBlurQuality::Full, "full" }, { MotionBlurQuality::Optimized, "optimized" } };

        Json motionBlurJson(const MotionBlurSettings& m) {
            return { { "enabled", m.enabled }, { "strength", m.strength },
                { "shutter_angle_degrees", m.shutterAngleDegrees },
                { "max_radius_pixels", m.maxRadiusPixels }, { "samples", m.samples },
                { "quality", enumName(m.quality, MotionBlurQualityNames) } };
        }

        void readMotionBlur(const Json& j, MotionBlurSettings& m) {
            read(j, "enabled", m.enabled);
            read(j, "strength", m.strength);
            read(j, "shutter_angle_degrees", m.shutterAngleDegrees);
            read(j, "max_radius_pixels", m.maxRadiusPixels);
            read(j, "samples", m.samples);
            readEnum(j, "quality", m.quality, MotionBlurQualityNames);
            if (!std::isfinite(m.strength)) m.strength = 1.0f;
            if (!std::isfinite(m.shutterAngleDegrees)) m.shutterAngleDegrees = 180.0f;
            m.strength = std::clamp(m.strength, 0.0f, 2.0f);
            m.shutterAngleDegrees = std::clamp(m.shutterAngleDegrees, 0.0f, 360.0f);
            m.maxRadiusPixels = std::clamp(m.maxRadiusPixels, 8u, 128u);
            m.samples = std::clamp(m.samples, 4u, 64u);
        }

        // M9c C8 (C8c: quality).
        constexpr std::pair<DepthOfFieldQuality, const char*> DepthOfFieldQualityNames[]{
            { DepthOfFieldQuality::Full, "full" }, { DepthOfFieldQuality::Optimized, "optimized" } };

        Json depthOfFieldJson(const DepthOfFieldSettings& d) {
            return { { "enabled", d.enabled }, { "strength", d.strength },
                { "max_radius_pixels", d.maxRadiusPixels }, { "rings", d.rings },
                { "quality", enumName(d.quality, DepthOfFieldQualityNames) } };
        }

        void readDepthOfField(const Json& j, DepthOfFieldSettings& d) {
            read(j, "enabled", d.enabled);
            read(j, "strength", d.strength);
            read(j, "max_radius_pixels", d.maxRadiusPixels);
            read(j, "rings", d.rings);
            readEnum(j, "quality", d.quality, DepthOfFieldQualityNames);
            if (!std::isfinite(d.strength)) d.strength = 1.0f;
            d.strength = std::clamp(d.strength, 0.0f, 2.0f);
            d.maxRadiusPixels = std::clamp(d.maxRadiusPixels, 8u, 128u);
            d.rings = std::clamp(d.rings, 2u, 16u);
        }

        // M9c C9.
        Json lensEffectsJson(const LensEffectsSettings& l) {
            return { { "vignette", l.vignette }, { "vignette_intensity", l.vignetteIntensity },
                { "vignette_falloff", l.vignetteFalloff },
                { "vignette_roundness", l.vignetteRoundness },
                { "chromatic_aberration", l.chromaticAberration },
                { "chromatic_aberration_strength", l.chromaticAberrationStrength },
                { "chromatic_aberration_samples", l.chromaticAberrationSamples },
                { "film_grain", l.filmGrain }, { "grain_intensity", l.grainIntensity },
                { "grain_size", l.grainSize }, { "grain_colour", l.grainColour },
                { "grain_response", l.grainResponse },
                { "flare", l.flare }, { "flare_intensity", l.flareIntensity },
                { "flare_threshold", l.flareThreshold },
                { "flare_ghosts", l.flareGhosts }, { "flare_ghost_size", l.flareGhostSize },
                { "flare_starburst", l.flareStarburst },
                { "flare_starburst_length", l.flareStarburstLength },
                { "flare_blades", l.flareBlades },
                { "flare_blade_rotation_degrees", l.flareBladeRotationDegrees } };
        }

        void readLensEffects(const Json& j, LensEffectsSettings& l) {
            const LensEffectsSettings defaults{};
            const auto number = [&j](const char* key, float& value, float fallback,
                float low, float high) {
                read(j, key, value);
                if (!std::isfinite(value)) value = fallback;
                value = std::clamp(value, low, high);
            };
            read(j, "vignette", l.vignette);
            number("vignette_intensity", l.vignetteIntensity, defaults.vignetteIntensity, 0.0f, 4.0f);
            number("vignette_falloff", l.vignetteFalloff, defaults.vignetteFalloff, 0.5f, 8.0f);
            number("vignette_roundness", l.vignetteRoundness, defaults.vignetteRoundness, 0.0f, 1.0f);
            read(j, "chromatic_aberration", l.chromaticAberration);
            number("chromatic_aberration_strength", l.chromaticAberrationStrength,
                defaults.chromaticAberrationStrength, 0.0f, 2.0f);
            read(j, "chromatic_aberration_samples", l.chromaticAberrationSamples);
            l.chromaticAberrationSamples = std::clamp(l.chromaticAberrationSamples, 3u, 16u);
            read(j, "film_grain", l.filmGrain);
            number("grain_intensity", l.grainIntensity, defaults.grainIntensity, 0.0f, 1.0f);
            number("grain_size", l.grainSize, defaults.grainSize, 0.5f, 8.0f);
            number("grain_colour", l.grainColour, defaults.grainColour, 0.0f, 1.0f);
            number("grain_response", l.grainResponse, defaults.grainResponse, 0.0f, 2.0f);
            read(j, "flare", l.flare);   // C9b
            number("flare_intensity", l.flareIntensity, defaults.flareIntensity, 0.0f, 4.0f);
            number("flare_threshold", l.flareThreshold, defaults.flareThreshold, 0.0f, 64.0f);
            read(j, "flare_ghosts", l.flareGhosts);
            l.flareGhosts = (std::min)(l.flareGhosts, 8u);
            number("flare_ghost_size", l.flareGhostSize, defaults.flareGhostSize, 0.25f, 4.0f);
            number("flare_starburst", l.flareStarburst, defaults.flareStarburst, 0.0f, 4.0f);
            number("flare_starburst_length", l.flareStarburstLength,
                defaults.flareStarburstLength, 0.25f, 4.0f);
            read(j, "flare_blades", l.flareBlades);
            l.flareBlades = std::clamp(l.flareBlades, 0, 16);
            number("flare_blade_rotation_degrees", l.flareBladeRotationDegrees,
                defaults.flareBladeRotationDegrees, -360.0f, 360.0f);
        }

        void readBloom(const Json& j, BloomSettings& b) {
            read(j, "enabled", b.enabled);
            read(j, "intensity", b.intensity);
            read(j, "radius", b.radius);
            read(j, "threshold", b.threshold);
            read(j, "knee", b.knee);
            read(j, "tint", b.tint);
            read(j, "levels", b.levels);
            readEnum(j, "anti_firefly", b.karis, KarisNames);
        }

        // M9c C5d: hue bands by name, and zone tints.
        constexpr std::array<const char*, Color::HueBandCount> HueBandNames{
            "red", "yellow", "green", "cyan", "blue", "magenta" };

        Json hueBandsJson(const Color::ColorGrade& g) {
            Json bands = Json::object();
            for (int b = 0; b < Color::HueBandCount; ++b)
                bands[HueBandNames[b]] = { { "hue_shift_degrees", g.hueBands[b].hueShiftDegrees },
                    { "saturation", g.hueBands[b].saturation },
                    { "exposure_stops", g.hueBands[b].exposureStops } };
            return bands;
        }

        Json tintJson(const Color::ZoneTint& t) {
            return { { "hue_degrees", t.hueDegrees }, { "strength", t.strength } };
        }

        void readTint(const Json& j, const char* key, Color::ZoneTint& t) {
            if (!j.contains(key) || !j[key].is_object()) return;
            read(j[key], "hue_degrees", t.hueDegrees);
            read(j[key], "strength", t.strength);
        }

        // M9c C5: the project grade ("grading"); vectors as [r, g, b].
        Json gradeJson(const Color::ColorGrade& g) {
            const auto v = [](glm::vec3 x) { return std::array<float, 3>{ x.x, x.y, x.z }; };
            return { { "temperature_k", g.temperatureKelvin }, { "tint", g.tint },
                { "contrast", g.contrast }, { "slope", v(g.slope) }, { "offset", v(g.offset) },
                { "power", v(g.power) }, { "saturation", g.saturation }, { "lift", v(g.lift) },
                { "gamma", v(g.gamma) }, { "gain", v(g.gain) },
                // M9c C5d: the perceptual set.
                { "perceptual_saturation", g.perceptualSaturation }, { "vibrance", g.vibrance },
                { "hue_bands", hueBandsJson(g) }, { "shadow_tint", tintJson(g.shadowTint) },
                { "midtone_tint", tintJson(g.midtoneTint) },
                { "highlight_tint", tintJson(g.highlightTint) },
                // M9c C5c: the look LUT asset (null: none).
                { "lut", g.lut.isNil() ? Json(nullptr) : Json(g.lut.toString()) },
                { "lut_strength", g.lutStrength } };
        }

        void readGrade(const Json& j, Color::ColorGrade& g) {
            const auto vec = [&j](const char* key, glm::vec3& x) {
                std::array<float, 3> a{ x.x, x.y, x.z };
                read(j, key, a);
                x = { a[0], a[1], a[2] };
            };
            read(j, "temperature_k", g.temperatureKelvin);
            read(j, "tint", g.tint);
            read(j, "contrast", g.contrast);
            vec("slope", g.slope);
            vec("offset", g.offset);
            vec("power", g.power);
            read(j, "saturation", g.saturation);
            vec("lift", g.lift);
            vec("gamma", g.gamma);
            vec("gain", g.gain);
            read(j, "perceptual_saturation", g.perceptualSaturation);
            read(j, "vibrance", g.vibrance);
            if (j.contains("hue_bands") && j["hue_bands"].is_object()) {
                const Json& bands = j["hue_bands"];
                for (int b = 0; b < Color::HueBandCount; ++b) {
                    if (!bands.contains(HueBandNames[b])) continue;
                    const Json& band = bands[HueBandNames[b]];
                    read(band, "hue_shift_degrees", g.hueBands[b].hueShiftDegrees);
                    read(band, "saturation", g.hueBands[b].saturation);
                    read(band, "exposure_stops", g.hueBands[b].exposureStops);
                }
            }
            readTint(j, "shadow_tint", g.shadowTint);
            readTint(j, "midtone_tint", g.midtoneTint);
            readTint(j, "highlight_tint", g.highlightTint);
            if (const auto lut = j.find("lut"); lut != j.end() && lut->is_string()) {
                if (const auto guid = AssetGuid::parse(lut->get<std::string>())) g.lut = *guid;
            }
            read(j, "lut_strength", g.lutStrength);
            g = Color::sanitised(g);
        }

        Json shadowJson(const ProjectShadowSettings& s) {
            return { { "filter", enumName(s.filterMode, FilterNames) },
                { "quality", enumName(s.qualityProfile, QualityNames) },
                { "directional_source_angular_diameter_degrees", s.directionalSourceAngularDiameterDegrees },
                { "maximum_penumbra_texels", s.maximumPenumbraTexels },
                { "directional_resolution", s.directionalResolution },
                { "maximum_directional_lights", s.maximumDirectionalLights },
                { "maximum_cascade_updates_per_light", s.maximumCascadeUpdatesPerLight },
                { "directional_maximum_distance_meters", s.directionalMaximumDistanceMeters },
                { "directional_split_lambda", s.directionalSplitLambda },
                { "directional_guard_band_fraction", s.directionalGuardBandFraction },
                { "directional_depth_padding_meters", s.directionalDepthPaddingMeters },
                { "directional_receiver_depth_bias_texels", s.directionalReceiverDepthBiasTexels },
                { "directional_receiver_plane_clamp_texels", s.directionalReceiverPlaneClampTexels },
                { "directional_normal_offset_texels", s.directionalNormalOffsetTexels },
                { "spot_atlas_resolution", s.spotAtlasResolution },
                { "maximum_spot_rendered_texels_per_frame", s.maximumSpotRenderedTexelsPerFrame },
                { "maximum_compatible_spot_stale_frames", s.maximumCompatibleSpotStaleFrames },
                { "point_pool_256_capacity", s.pointPool256Capacity },
                { "point_pool_512_capacity", s.pointPool512Capacity },
                { "point_pool_1024_capacity", s.pointPool1024Capacity },
                { "maximum_point_rendered_texels_per_frame", s.maximumPointRenderedTexelsPerFrame },
                { "maximum_compatible_point_stale_frames", s.maximumCompatiblePointStaleFrames },
                // M7.8 virtual shadow maps (ADR-0022 section 9).
                { "representation", enumName(s.virtualMaps.representation, RepresentationNames) },
                { "virtual_pool_pages", s.virtualMaps.poolPages },
                { "virtual_map_slots", s.virtualMaps.mapSlots },
                { "virtual_first_clip_level", s.virtualMaps.firstClipLevel },
                { "virtual_resolution_bias", s.virtualMaps.resolutionBias },
                { "virtual_raster_pages_per_frame", s.virtualMaps.rasterPagesPerFrame },
                { "virtual_caster_triangles_per_frame", s.virtualMaps.casterTrianglesPerFrame } };
        }
        void readShadows(const Json& j, ProjectShadowSettings& s) {
            readEnum(j, "filter", s.filterMode, FilterNames);
            readEnum(j, "quality", s.qualityProfile, QualityNames);
            read(j, "directional_source_angular_diameter_degrees", s.directionalSourceAngularDiameterDegrees);
            read(j, "maximum_penumbra_texels", s.maximumPenumbraTexels);
            read(j, "directional_resolution", s.directionalResolution);
            read(j, "maximum_directional_lights", s.maximumDirectionalLights);
            read(j, "maximum_cascade_updates_per_light", s.maximumCascadeUpdatesPerLight);
            read(j, "directional_maximum_distance_meters", s.directionalMaximumDistanceMeters);
            read(j, "directional_split_lambda", s.directionalSplitLambda);
            read(j, "directional_guard_band_fraction", s.directionalGuardBandFraction);
            read(j, "directional_depth_padding_meters", s.directionalDepthPaddingMeters);
            read(j, "directional_receiver_depth_bias_texels", s.directionalReceiverDepthBiasTexels);
            read(j, "directional_receiver_plane_clamp_texels", s.directionalReceiverPlaneClampTexels);
            read(j, "directional_normal_offset_texels", s.directionalNormalOffsetTexels);
            read(j, "spot_atlas_resolution", s.spotAtlasResolution);
            read(j, "maximum_spot_rendered_texels_per_frame", s.maximumSpotRenderedTexelsPerFrame);
            read(j, "maximum_compatible_spot_stale_frames", s.maximumCompatibleSpotStaleFrames);
            read(j, "point_pool_256_capacity", s.pointPool256Capacity);
            read(j, "point_pool_512_capacity", s.pointPool512Capacity);
            read(j, "point_pool_1024_capacity", s.pointPool1024Capacity);
            read(j, "maximum_point_rendered_texels_per_frame", s.maximumPointRenderedTexelsPerFrame);
            read(j, "maximum_compatible_point_stale_frames", s.maximumCompatiblePointStaleFrames);
            readEnum(j, "representation", s.virtualMaps.representation, RepresentationNames);
            read(j, "virtual_pool_pages", s.virtualMaps.poolPages);
            read(j, "virtual_map_slots", s.virtualMaps.mapSlots);
            read(j, "virtual_first_clip_level", s.virtualMaps.firstClipLevel);
            read(j, "virtual_resolution_bias", s.virtualMaps.resolutionBias);
            read(j, "virtual_raster_pages_per_frame", s.virtualMaps.rasterPagesPerFrame);
            read(j, "virtual_caster_triangles_per_frame", s.virtualMaps.casterTrianglesPerFrame);
            s.virtualMaps = sanitised(s.virtualMaps);
        }

        Json probeJson(const ProjectReflectionProbeSettings& p) {
            return { { "maximum_rendered_texels_per_frame", p.maximumRenderedTexelsPerFrame },
                { "maximum_faces_per_probe_per_frame", p.maximumFacesPerProbePerFrame },
                { "maximum_captures_in_flight", p.maximumCapturesInFlight },
                { "minimum_realtime_frames_between_captures", p.minimumRealtimeFramesBetweenCaptures },
                { "prefilter_sample_count", p.prefilterSampleCount } };
        }
        void readProbes(const Json& j, ProjectReflectionProbeSettings& p) {
            read(j, "maximum_rendered_texels_per_frame", p.maximumRenderedTexelsPerFrame);
            read(j, "maximum_faces_per_probe_per_frame", p.maximumFacesPerProbePerFrame);
            read(j, "maximum_captures_in_flight", p.maximumCapturesInFlight);
            read(j, "minimum_realtime_frames_between_captures", p.minimumRealtimeFramesBetweenCaptures);
            read(j, "prefilter_sample_count", p.prefilterSampleCount);
        }

        // Settings are single precision; write them at that precision
        // (0.7, not 0.699999988079071) so the file reads and diffs cleanly.
        void roundFloats(Json& value) {
            if (value.is_number_float()) {
                char text[32];
                std::snprintf(text, sizeof(text), "%.7g", value.get<double>());
                value = std::strtod(text, nullptr);
            }
            else if (value.is_structured()) {
                for (Json& child : value) roundFloats(child);
            }
        }

    } // namespace

    std::filesystem::path defaultProjectSettingsPath() {
        return std::filesystem::path(PROJECT_ROOT_DIR) / "project.settings.json";
    }

    bool loadProjectSettings(const std::filesystem::path& path, ApplicationConfig& config,
        std::string& diagnostic) {
        diagnostic.clear();
        std::error_code error;
        if (!std::filesystem::exists(path, error)) return true;
        Json root;
        try {
            std::ifstream stream(path, std::ios::binary);
            root = Json::parse(stream);
        }
        catch (const std::exception& exception) {
            diagnostic = "Project settings ignored (" + path.string() + "): " + exception.what();
            return false;
        }
        if (!root.is_object()) {
            diagnostic = "Project settings ignored (" + path.string() + "): not a JSON object";
            return false;
        }
        if (const auto display = root.find("display"); display != root.end() && display->is_object()) {
            read(*display, "exposure_ev", config.manualExposureEv);
            read(*display, "paper_white_nits", config.paperWhiteNits);
            read(*display, "peak_nits", config.peakNits);
            readEnum(*display, "output_lut", config.outputLutMode, OutputLutNames);
            readEnum(*display, "peak_source", config.peakSource, PeakSourceNames);
            if (const auto edge = display->find("aces2_gamut_edge");
                edge != display->end() && edge->is_string())
                config.aces2AcademyExactGamutEdge = edge->get<std::string>() == "academy";
            read(*display, "dither", config.outputDither.enabled);   // M9c C6
            read(*display, "dither_strength", config.outputDither.strength);
            if (!std::isfinite(config.outputDither.strength)) config.outputDither.strength = 1.0f;
            config.outputDither.strength = std::clamp(config.outputDither.strength, 0.0f, 2.0f);
        }
        // A schema 1 file predates operators: it keeps ACES 2, the look it was made
        // with (the engine default became Iridium Neutral at owner gate 2).
        int schema = 1;
        read(root, "schema_version", schema);
        if (schema < 2) config.outputOperator = Color::OutputOperator::Aces2;
        // M9d D4: the standard observer. Missing: the current value stays.
        if (const auto color = root.find("color"); color != root.end() && color->is_object()) {
            std::string name;
            read(*color, "observer", name);
            if (const auto observer = Color::parseStandardObserver(name))
                config.colorObserver = *observer;
            // M9d D5: thin-film interference.
            read(*color, "thin_film", config.thinFilm);
            float strength = config.thinFilmStrength;
            read(*color, "thin_film_strength", strength);
            if (std::isfinite(strength)) config.thinFilmStrength = std::clamp(strength, 0.0f, 1.0f);
            std::string model;
            read(*color, "thin_film_model", model);
            if (model == "spectral") config.thinFilmLegacyCosine = false;
            else if (model == "cosine") config.thinFilmLegacyCosine = true;
            // M9d D6: dispersion.
            read(*color, "dispersion", config.dispersion);
            float dispersionStrength = config.dispersionStrength;
            read(*color, "dispersion_strength", dispersionStrength);
            if (std::isfinite(dispersionStrength))
                config.dispersionStrength = std::clamp(dispersionStrength, 0.0f, 1.0f);
            int samples = config.dispersionSamples;
            read(*color, "dispersion_samples", samples);
            config.dispersionSamples = std::clamp(samples, 1, 64);
            samples = config.dispersionStaticSamples;
            read(*color, "dispersion_static_samples", samples);
            config.dispersionStaticSamples = std::clamp(samples, 1, 64);
            // M9d D7: emissive balance.
            float balance = config.emissiveBalance;
            read(*color, "emissive_balance", balance);
            if (std::isfinite(balance)) config.emissiveBalance = std::clamp(balance, 0.0f, 1.0f);
        }
        if (const auto output = root.find("output"); output != root.end() && output->is_object()) {
            readEnum(*output, "operator", config.outputOperator, OperatorNames);
            float white = config.neutral.referenceWhiteNits;
            read(*output, "reference_white_nits", white);
            if (std::isfinite(white) && white >= 80.0f && white <= 1000.0f)
                config.neutral.referenceWhiteNits = white;
            float start = config.neutral.gamutCompressionStart;
            read(*output, "neutral_gamut_start", start);
            if (std::isfinite(start) && start >= 0.0f && start <= 0.99f)
                config.neutral.gamutCompressionStart = start;
            float focus = config.neutral.gamutCompressionFocus;
            read(*output, "neutral_gamut_focus", focus);
            if (std::isfinite(focus) && focus >= 0.0f && focus <= 1.0f)
                config.neutral.gamutCompressionFocus = focus;
        }
        if (const auto grading = root.find("grading"); grading != root.end() && grading->is_object())
            readGrade(*grading, config.grade);
        if (const auto aa = root.find("anti_aliasing"); aa != root.end() && aa->is_object()) {
            readEnum(*aa, "mode", config.antiAliasing, AntiAliasingNames);
            if (const auto taa = aa->find("taa"); taa != aa->end() && taa->is_object()) {
                TemporalAntiAliasingTuning tuning = config.taaTuning.value_or(TemporalAntiAliasingTuning{});
                readTaa(*taa, tuning);
                config.taaTuning = tuning;
            }
        }
        if (const auto exposure = root.find("exposure"); exposure != root.end() && exposure->is_object()) {
            readEnum(*exposure, "mode", config.exposureMode, ExposureNames);
            AutoExposureSettings settings = config.autoExposureSettings.value_or(AutoExposureSettings{});
            readExposure(*exposure, settings);
            config.autoExposureSettings = settings;
        }
        if (const auto bloom = root.find("bloom"); bloom != root.end() && bloom->is_object())
            readBloom(*bloom, config.bloom);
        if (const auto blur = root.find("motion_blur"); blur != root.end() && blur->is_object())
            readMotionBlur(*blur, config.motionBlur);   // M9c C7
        if (const auto dof = root.find("depth_of_field"); dof != root.end() && dof->is_object())
            readDepthOfField(*dof, config.depthOfField);   // M9c C8
        if (const auto lens = root.find("lens_effects"); lens != root.end() && lens->is_object())
            readLensEffects(*lens, config.lensEffects);   // M9c C9
        if (const auto textures = root.find("texture_filtering");
            textures != root.end() && textures->is_object()) {
            uint32_t anisotropy = config.textureAnisotropy;
            read(*textures, "anisotropy", anisotropy);
            if (validTextureAnisotropy(anisotropy)) config.textureAnisotropy = anisotropy;
        }
        // M8: the virtualized geometry detail level (ignored on the indexed path).
        if (const auto geometry = root.find("geometry");
            geometry != root.end() && geometry->is_object()) {
            float pixels = config.geometryErrorPixels;
            float texels = config.geometryShadowErrorTexels;
            read(*geometry, "error_pixels", pixels);
            read(*geometry, "shadow_error_texels", texels);
            if (std::isfinite(pixels))
                config.geometryErrorPixels = std::clamp(pixels, 0.25f, 16.0f);
            if (std::isfinite(texels))
                config.geometryShadowErrorTexels = std::clamp(texels, 0.1f, 16.0f);
            // M8b.4: the cluster page pool (0 = everything resident).
            uint32_t budget = config.geometryPageBudgetMiB;
            read(*geometry, "page_budget_mib", budget);
            config.geometryPageBudgetMiB = std::min(budget, GeometryClusterPoolMaximumMiB);
            // M8b.6: the geometry path (applies at start; --geometry-path wins).
            std::string path(geometryPathName(config.geometryPath));
            read(*geometry, "path", path);
            if (const auto parsed = parseGeometryPath(path)) config.geometryPath = *parsed;
        }
        if (const auto shadows = root.find("shadows"); shadows != root.end() && shadows->is_object())
            readShadows(*shadows, config.shadowSettings);
        if (const auto probes = root.find("reflection_probes"); probes != root.end() && probes->is_object())
            readProbes(*probes, config.reflectionProbeSettings);
        return true;
    }

    bool loadColorGradeFile(const std::filesystem::path& path, Color::ColorGrade& grade,
        std::string& diagnostic, std::shared_ptr<const Color::ColorLut>* lut) {
        diagnostic.clear();
        try {
            std::ifstream stream(path, std::ios::binary);
            if (!stream) {
                diagnostic = "Cannot open grade file " + path.string();
                return false;
            }
            const Json root = Json::parse(stream);
            const auto nested = root.find("grading");
            const Json& j = nested != root.end() && nested->is_object() ? *nested : root;
            if (!j.is_object()) {
                diagnostic = "Grade file " + path.string() + " is not a JSON object";
                return false;
            }
            Color::ColorGrade loaded{};
            readGrade(j, loaded);
            if (const auto file = j.find("lut_file"); file != j.end()) {   // M9c C5c
                if (!lut || !file->is_string()) {
                    diagnostic = "Grade file " + path.string() + ": lut_file is not supported here";
                    return false;
                }
                const std::filesystem::path cubePath =
                    path.parent_path() / std::filesystem::path(file->get<std::string>());
                std::ifstream cube(cubePath, std::ios::binary);
                if (!cube) {
                    diagnostic = "Cannot open look LUT " + cubePath.string();
                    return false;
                }
                const std::string text((std::istreambuf_iterator<char>(cube)),
                    std::istreambuf_iterator<char>());
                Color::CubeLutParseResult parsed = Color::parseCubeLut(text);
                if (!parsed.lut) {
                    diagnostic = "Look LUT " + cubePath.string() + ": " + parsed.error;
                    return false;
                }
                // A GUID from the bytes: the same file is the same LUT in every run.
                const std::string hash = sha256(std::as_bytes(std::span(text)));
                std::array<uint8_t, 16> bytes{};
                for (size_t i = 0; i < bytes.size(); ++i)
                    bytes[i] = static_cast<uint8_t>(std::stoul(hash.substr(2 * i, 2), nullptr, 16));
                uint64_t milliseconds = 0;
                for (size_t i = 0; i < 6; ++i) milliseconds = (milliseconds << 8) | bytes[i];
                std::array<uint8_t, 10> rest{};
                std::copy(bytes.begin() + 6, bytes.end(), rest.begin());
                loaded.lut = AssetGuid::fromUuidV7Fields(milliseconds, rest);
                *lut = std::make_shared<const Color::ColorLut>(std::move(*parsed.lut));
            }
            loaded = Color::sanitised(loaded);
            grade = loaded;
            return true;
        }
        catch (const std::exception& exception) {
            diagnostic = "Grade file " + path.string() + ": " + exception.what();
            return false;
        }
    }

    bool saveProjectSettings(const std::filesystem::path& path, const ApplicationConfig& config,
        std::string& diagnostic) {
        diagnostic.clear();
        Json root{
            { "schema_version", SchemaVersion },
            { "display", { { "exposure_ev", config.manualExposureEv },
                { "paper_white_nits", config.paperWhiteNits },
                { "peak_nits", config.peakNits },
                { "output_lut", enumName(config.outputLutMode, OutputLutNames) },
                { "peak_source", enumName(config.peakSource, PeakSourceNames) },
                { "aces2_gamut_edge", config.aces2AcademyExactGamutEdge ? "academy" : "smooth" },
                { "dither", config.outputDither.enabled },
                { "dither_strength", config.outputDither.strength } } },
            { "output", { { "operator", Color::bakesToOutputLut(config.outputOperator)
                    ? enumName(config.outputOperator, OperatorNames) : "aces2" },
                { "reference_white_nits", config.neutral.referenceWhiteNits },
                { "neutral_gamut_start", config.neutral.gamutCompressionStart },
                { "neutral_gamut_focus", config.neutral.gamutCompressionFocus } } },
            { "color", { { "observer",
                    std::string(Color::standardObserverName(config.colorObserver)) },
                { "thin_film", config.thinFilm },
                { "thin_film_strength", config.thinFilmStrength },
                { "thin_film_model", config.thinFilmLegacyCosine ? "cosine" : "spectral" },
                { "dispersion", config.dispersion },
                { "dispersion_strength", config.dispersionStrength },
                { "dispersion_samples", config.dispersionSamples },
                { "dispersion_static_samples", config.dispersionStaticSamples },
                { "emissive_balance", config.emissiveBalance } } },
            { "anti_aliasing", { { "mode", enumName(config.antiAliasing, AntiAliasingNames) },
                { "taa", taaJson(config.taaTuning.value_or(TemporalAntiAliasingTuning{})) } } },
            { "exposure", [&] {
                Json exposure = exposureJson(config.autoExposureSettings.value_or(AutoExposureSettings{}));
                exposure["mode"] = enumName(config.exposureMode, ExposureNames);
                return exposure;
            }() },
            { "bloom", bloomJson(config.bloom) },
            { "motion_blur", motionBlurJson(config.motionBlur) },
            { "depth_of_field", depthOfFieldJson(config.depthOfField) },
            { "lens_effects", lensEffectsJson(config.lensEffects) },
            { "texture_filtering", { { "anisotropy", config.textureAnisotropy } } },
            { "geometry", { { "error_pixels", config.geometryErrorPixels },
                { "shadow_error_texels", config.geometryShadowErrorTexels },
                { "page_budget_mib", config.geometryPageBudgetMiB },
                { "path", std::string(geometryPathName(config.geometryPath)) } } },
            { "grading", gradeJson(config.grade) },
            { "shadows", shadowJson(config.shadowSettings) },
            { "reflection_probes", probeJson(config.reflectionProbeSettings) },
        };
        roundFloats(root);
        std::filesystem::path temporary = path;
        temporary += ".tmp";
        {
            std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
            if (!stream) {
                diagnostic = "Could not write " + temporary.string();
                return false;
            }
            stream << root.dump(2) << '\n';
            if (!stream) {
                diagnostic = "Could not write " + temporary.string();
                return false;
            }
        }
        std::error_code error;
        std::filesystem::rename(temporary, path, error);
        if (error) {
            diagnostic = "Could not replace " + path.string() + ": " + error.message();
            return false;
        }
        return true;
    }

} // namespace Iridium
