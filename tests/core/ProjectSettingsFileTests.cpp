// M9.8c: the persisted Project Settings file round-trips the authored subset,
// tolerates missing and unknown fields, and reports (without applying) a
// malformed file.
#include "app/ApplicationConfig.h"
#include "app/ProjectSettingsFile.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

    using namespace Iridium;

    int failures = 0;
#define CHECK(condition)                                                              \
    do {                                                                              \
        if (!(condition)) {                                                           \
            std::cerr << "check failed: " #condition " (" << __FILE__ << ":" << __LINE__ \
                      << ")\n";                                                       \
            ++failures;                                                               \
        }                                                                             \
    } while (false)

    std::filesystem::path scratch(const char* name) {
        const std::filesystem::path directory =
            std::filesystem::temp_directory_path() / "iridium-project-settings-tests";
        std::filesystem::create_directories(directory);
        return directory / name;
    }

    void testRoundTrip() {
        ApplicationConfig authored{};
        authored.antiAliasing = AntiAliasingMode::None;
        TemporalAntiAliasingTuning taa{};
        taa.minimumHistoryWeight = 0.85f;
        taa.motionPixelsForMinimum = 6.0f;
        authored.taaTuning = taa;
        authored.exposureMode = ExposureMode::Manual;
        AutoExposureSettings exposure{};
        exposure.adaptation = ExposureAdaptation::Linear;
        exposure.speedUpEvPerSecond = 0.75f;
        exposure.maximumEvPerSecond = 2.5f;
        exposure.minimumEv100 = 3.0f;
        authored.autoExposureSettings = exposure;
        authored.bloom.enabled = false;
        authored.bloom.intensity = 0.1f;
        authored.bloom.radius = 0.4f;
        authored.bloom.threshold = 1.5f;
        authored.bloom.tint = { 1.0f, 0.8f, 0.6f };
        authored.bloom.karis = BloomKarisMode::On;
        authored.motionBlur.enabled = true;              // M9c C7 / C7c
        authored.motionBlur.strength = 0.75f;
        authored.motionBlur.shutterAngleDegrees = 270.0f;
        authored.motionBlur.maxRadiusPixels = 48u;
        authored.motionBlur.samples = 24u;
        authored.motionBlur.quality = MotionBlurQuality::Full;    // not the default (gate 3)
        authored.depthOfField.enabled = true;            // M9c C8
        authored.depthOfField.strength = 1.5f;
        authored.depthOfField.maxRadiusPixels = 64u;
        authored.depthOfField.rings = 12u;
        authored.depthOfField.quality = DepthOfFieldQuality::Full;   // C8c; not the default (gate 3)
        authored.lensEffects.vignette = true;            // M9c C9
        authored.lensEffects.vignetteIntensity = 1.5f;
        authored.lensEffects.chromaticAberration = true;
        authored.lensEffects.chromaticAberrationSamples = 7u;
        authored.lensEffects.filmGrain = true;
        authored.lensEffects.grainSize = 2.0f;
        authored.lensEffects.flare = true;               // C9b
        authored.lensEffects.flareGhosts = 3u;
        authored.lensEffects.flareThreshold = 6.0f;
        authored.lensEffects.flareBlades = 5;
        authored.lensEffects.flareBladeRotationDegrees = 15.0f;
        authored.textureAnisotropy = 4;
        authored.geometryErrorPixels = 0.5f;             // M8
        authored.geometryShadowErrorTexels = 2.0f;
        authored.manualExposureEv = 1.25;
        authored.paperWhiteNits = 240.0;
        authored.outputLutMode = OutputLutMode::Pinned;     // M9c C3 (non-default)
        authored.peakSource = DisplayPeakSource::MonitorEdid;
        authored.aces2AcademyExactGamutEdge = true;
        authored.outputOperator = Color::OutputOperator::IridiumNeutral;   // M9c C4
        authored.neutral.referenceWhiteNits = 250.0f;
        authored.neutral.gamutCompressionStart = 0.7f;
        authored.neutral.gamutCompressionFocus = 0.5f;
        authored.grade.temperatureKelvin = 5200.0f;   // M9c C5
        authored.grade.contrast = 1.2f;
        authored.grade.slope = { 1.1f, 1.0f, 0.9f };
        authored.grade.lift = { 0.01f, 0.0f, -0.01f };
        authored.shadowSettings.qualityProfile = ShadowQualityProfile::High;
        authored.shadowSettings.maximumPenumbraTexels = 32.0f;
        authored.reflectionProbeSettings.prefilterSampleCount = 128;

        const std::filesystem::path path = scratch("roundtrip.json");
        std::string diagnostic;
        CHECK(saveProjectSettings(path, authored, diagnostic));
        CHECK(diagnostic.empty());

        ApplicationConfig loaded{};
        CHECK(loadProjectSettings(path, loaded, diagnostic));
        CHECK(loaded.antiAliasing == AntiAliasingMode::None);
        CHECK(loaded.taaTuning == authored.taaTuning);
        CHECK(loaded.exposureMode == ExposureMode::Manual);
        CHECK(loaded.autoExposureSettings == authored.autoExposureSettings);
        CHECK(loaded.bloom == authored.bloom);
        CHECK(loaded.motionBlur == authored.motionBlur);
        CHECK(loaded.depthOfField == authored.depthOfField);
        CHECK(loaded.lensEffects == authored.lensEffects);
        CHECK(loaded.textureAnisotropy == 4u);
        CHECK(loaded.geometryErrorPixels == 0.5f);
        CHECK(loaded.geometryShadowErrorTexels == 2.0f);
        CHECK(loaded.manualExposureEv == authored.manualExposureEv);
        CHECK(loaded.paperWhiteNits == authored.paperWhiteNits);
        CHECK(loaded.outputLutMode == OutputLutMode::Pinned);
        CHECK(loaded.peakSource == DisplayPeakSource::MonitorEdid);
        CHECK(loaded.aces2AcademyExactGamutEdge);
        CHECK(loaded.outputOperator == Color::OutputOperator::IridiumNeutral);
        CHECK(loaded.neutral == authored.neutral);
        CHECK(loaded.grade == authored.grade);
        CHECK(loaded.shadowSettings.qualityProfile == ShadowQualityProfile::High);
        CHECK(loaded.shadowSettings.maximumPenumbraTexels == 32.0f);
        CHECK(loaded.reflectionProbeSettings.prefilterSampleCount == 128u);
        // Machine-specific state is not persisted.
        CHECK(loaded.outputTransport == ApplicationConfig{}.outputTransport);
    }

    void testTolerance() {
        const std::filesystem::path path = scratch("partial.json");
        {
            std::ofstream stream(path, std::ios::binary | std::ios::trunc);
            stream << R"({ "schema_version": 1, "future_section": { "x": 1 },
                "bloom": { "intensity": 0.2, "radius": "not a number", "unknown": true },
                "exposure": { "mode": "sideways" },
                "texture_filtering": { "anisotropy": 3 } })";
        }
        ApplicationConfig config{};
        const ApplicationConfig defaults{};
        std::string diagnostic;
        CHECK(loadProjectSettings(path, config, diagnostic));
        CHECK(config.bloom.intensity == 0.2f);
        CHECK(config.bloom.radius == defaults.bloom.radius);       // wrong type: kept
        CHECK(config.exposureMode == defaults.exposureMode);       // unknown name: kept
        CHECK(config.antiAliasing == defaults.antiAliasing);       // missing: kept
        CHECK(config.textureAnisotropy == defaults.textureAnisotropy); // invalid level: kept
        CHECK(defaults.textureAnisotropy == DefaultTextureAnisotropy);
        // M9c C4: a schema 1 file has no "output" section and keeps ACES 2, although
        // the engine default is Iridium Neutral (owner gate 2).
        CHECK(defaults.outputOperator == Color::OutputOperator::IridiumNeutral);
        CHECK(defaults.neutral.gamutCompressionFocus == 1.0f);
        CHECK(config.outputOperator == Color::OutputOperator::Aces2);
        CHECK(config.neutral == NeutralOperatorSettings{});

        // Diagnostic operators do not persist: a file naming one keeps the default.
        const std::filesystem::path legacyPath = scratch("legacy-operator.json");
        {
            std::ofstream stream(legacyPath, std::ios::binary | std::ios::trunc);
            stream << R"({ "schema_version": 2, "output": { "operator": "legacy",
                "reference_white_nits": 5000, "neutral_gamut_start": 0.5 } })";
        }
        ApplicationConfig legacy{};
        CHECK(loadProjectSettings(legacyPath, legacy, diagnostic));
        CHECK(legacy.outputOperator == Color::OutputOperator::IridiumNeutral);   // kept
        CHECK(legacy.neutral.referenceWhiteNits == 203.0f);         // out of range: kept
        CHECK(legacy.neutral.gamutCompressionStart == 0.5f);

        // A missing file is not an error and changes nothing.
        ApplicationConfig untouched{};
        CHECK(loadProjectSettings(scratch("does-not-exist.json"), untouched, diagnostic));
        CHECK(diagnostic.empty());
        CHECK(untouched.bloom == defaults.bloom);
    }

    void testMalformed() {
        const std::filesystem::path path = scratch("malformed.json");
        {
            std::ofstream stream(path, std::ios::binary | std::ios::trunc);
            stream << "{ \"bloom\": { \"intensity\": 0.2 ";
        }
        ApplicationConfig config{};
        std::string diagnostic;
        CHECK(!loadProjectSettings(path, config, diagnostic));
        CHECK(!diagnostic.empty());
        CHECK(config.bloom == ApplicationConfig{}.bloom);
    }

} // namespace

int main() {
    testRoundTrip();
    testTolerance();
    testMalformed();
    if (failures == 0) std::cout << "[PASS] Project settings file\n";
    return failures == 0 ? 0 : 1;
}
