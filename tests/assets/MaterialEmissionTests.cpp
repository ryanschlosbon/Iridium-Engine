// M9d D4: emission from a temperature (material/MaterialEmission.h), from the
// material edit to the packed GPU record.
//   - Off is the default, and a material that leaves it off is bit-identical to one
//     that never mentions it: same content hash, same cooked record, same packed
//     record.
//   - Colour only keeps the authored brightness and takes the blackbody's hue.
//   - Physical takes the luminance Planck's law gives, times the emissivity, on the
//     lights' scale, limited to the scene target's range.
//   - The cooked record round-trips, and the packed record follows the observer.
#include "assets/material/CompiledMaterialProduct.h"
#include "material/MaterialAuthoringPatch.h"
#include "material/MaterialCompiler.h"
#include "material/MaterialEmission.h"
#include "material/MaterialRuntime.h"
#include "renderer/color/SceneColor.h"
#include "renderer/color/Spectral.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstring>
#include <iostream>
#include <string>

namespace {

    using namespace Iridium;
    using Json = nlohmann::json;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    bool near(float actual, float expected, float tolerance) {
        if (std::abs(actual - expected) <= tolerance) return true;
        std::cerr << "  " << actual << " expected " << expected << " (tolerance "
            << tolerance << ")\n";
        return false;
    }

    constexpr const char* Extension = "IRIDIUM_materials_emission_temperature";

    // A glTF material with an emissive colour and strength, and optionally the
    // emission override.
    SourceMaterial sourceMaterial(const Json& emission = nullptr) {
        Json material{ { "name", "emitter" }, { "emissiveFactor", { 1.0, 0.5, 0.25 } },
            { "extensions", { { "KHR_materials_emissive_strength",
                { { "emissiveStrength", 4.0 } } } } } };
        if (!emission.is_null()) material["extensions"][Extension] = emission;
        const auto document = importGltfSourceMaterialsJson(Json{
            { "asset", { { "version", "2.0" } } }, { "materials", { material } } }.dump());
        if (document.hasErrors() || document.materials().empty()) {
            std::cerr << "  the test material did not import\n";
            return {};
        }
        return document.materials().front();
    }

    std::shared_ptr<const CompiledMaterial> compile(const Json& emission = nullptr) {
        const MaterialCompileResult result = compileSourceMaterial(sourceMaterial(emission));
        if (!result.succeeded()) {
            for (const auto& diagnostic : result.diagnostics)
                std::cerr << "  " << diagnostic.code << ": " << diagnostic.message << '\n';
            return nullptr;
        }
        return result.material;
    }

    PackedGpuMaterial pack(const std::shared_ptr<const CompiledMaterial>& compiled,
        Color::StandardObserver observer = Color::DefaultObserver) {
        const MaterialInstance instance(compiled);
        MaterialPackingContext context{};
        context.observer = observer;
        const MaterialPackResult packed = packMaterialInstance(instance, context);
        return packed.succeeded() ? *packed.material : PackedGpuMaterial{};
    }

    bool testOffIsAbsent() {
        const auto absent = compile();
        const auto off = compile({ { "mode", 0 }, { "temperature", 2700.0 },
            { "emissivity", 0.5 } });
        CHECK(absent && off);
        CHECK(off->standard.emission.isDefault());
        CHECK(off->contentHash == absent->contentHash);
        CHECK(off->featureFlags == absent->featureFlags);
        CHECK(serializeCompiledMaterial(*off) == serializeCompiledMaterial(*absent));
        const PackedGpuMaterial a = pack(absent);
        const PackedGpuMaterial b = pack(off);
        CHECK(std::memcmp(&a, &b, sizeof(PackedGpuMaterial)) == 0);
        // The authored record: the Rec.709 factor and strength, no temperature bits.
        CHECK(a.emissiveFactorStrength == (std::array<float, 4>{ 1.0f, 0.5f, 0.25f, 4.0f }));
        CHECK((a.featureFlags & (MaterialFeaturePackedEmissionTemperature |
            MaterialFeaturePackedEmissionCie2015)) == 0);
        CHECK(a.surfaceParameters[2] == 0.0f);
        // The observer does not touch it.
        PackedGpuMaterial untouched = a;
        CHECK(!applyMaterialEmissionObserver(untouched,
            Color::StandardObserver::Cie2015TwoDegree));
        CHECK(std::memcmp(&a, &untouched, sizeof(PackedGpuMaterial)) == 0);
        return true;
    }

    bool testColourOnly() {
        const auto compiled = compile({ { "mode", 1 }, { "temperature", 2700.0 } });
        CHECK(compiled);
        CHECK(compiled->standard.emission.mode == MaterialEmissionMode::TemperatureColor);
        CHECK(compiled->standard.emission.temperatureKelvin == 2700.0f);
        // The imported values are kept: turning the override off restores them.
        CHECK(compiled->standard.emissiveFactor == glm::vec3(1.0f, 0.5f, 0.25f));
        CHECK(compiled->standard.emissiveStrength == 4.0f);
        CHECK(compiled->contentHash != compile()->contentHash);

        const PackedGpuMaterial packed = pack(compiled);
        CHECK((packed.featureFlags & MaterialFeaturePackedEmissionTemperature) != 0);
        CHECK((packed.featureFlags & MaterialFeaturePackedEmissionCie2015) == 0);
        CHECK(packed.surfaceParameters[2] == 2700.0f);
        const Color::Vec3 blackbody = Color::blackbodyAcesCg(2700.0);
        for (size_t c = 0; c < 3; ++c)
            CHECK(near(packed.emissiveFactorStrength[c], static_cast<float>(blackbody[c]), 1.0e-6f));
        // The brightness is the authored emission's luminance.
        const Color::Rgb authored = Color::linearSrgbToAcesCg({ 1.0, 0.5, 0.25 });
        const float authoredLuminance = static_cast<float>(
            Color::acesCgLuminance({ authored.r, authored.g, authored.b })) * 4.0f;
        CHECK(near(packed.emissiveFactorStrength[3], authoredLuminance, 1.0e-5f));
        const glm::vec3 emitted = glm::vec3(packed.emissiveFactorStrength[0],
            packed.emissiveFactorStrength[1], packed.emissiveFactorStrength[2]) *
            packed.emissiveFactorStrength[3];
        CHECK(near(acesCgLuminance(emitted), authoredLuminance, 1.0e-4f));

        // The CPU twin of the shader: the same colour, with the texture as a mask by
        // its luminance (no texture: 1).
        const CanonicalMaterialSurface surface = evaluateMaterialSurface(*compiled, {});
        for (int c = 0; c < 3; ++c) CHECK(near(surface.emissive[c], emitted[c], 1.0e-4f));
        return true;
    }

    bool testPhysical() {
        const auto compiled = compile({ { "mode", 2 }, { "temperature", 1500.0 },
            { "emissivity", 0.8 } });
        CHECK(compiled);
        const PackedGpuMaterial packed = pack(compiled);
        const float nits = static_cast<float>(Color::blackbodyLuminanceNits(1500.0)) * 0.8f;
        CHECK(near(packed.emissiveFactorStrength[3], nits * EmissionNitsToScene,
            nits * EmissionNitsToScene * 1.0e-5f));
        // It does not depend on the imported emissive values at all.
        MaterialEmissionSettings settings{ MaterialEmissionMode::TemperaturePhysical, 1500.0f, 0.8f };
        const ResolvedTemperatureEmission a = resolveTemperatureEmission(settings,
            glm::vec3(0.0f), 0.0f, Color::DefaultObserver);
        const ResolvedTemperatureEmission b = resolveTemperatureEmission(settings,
            glm::vec3(1.0f), 100.0f, Color::DefaultObserver);
        CHECK(a.strength == b.strength && a.strength == packed.emissiveFactorStrength[3]);
        CHECK(!a.limited);
        // A black material glows in physical mode.
        Json black{ { "name", "black" }, { "extensions", { { Extension,
            { { "mode", 2 }, { "temperature", 1500.0 } } } } } };
        const auto document = importGltfSourceMaterialsJson(Json{
            { "asset", { { "version", "2.0" } } }, { "materials", { black } } }.dump());
        CHECK(!document.hasErrors());
        const MaterialCompileResult blackResult = compileSourceMaterial(document.materials().front());
        CHECK(blackResult.succeeded());
        CHECK((blackResult.material->featureFlags & MaterialFeatureEmissive) != 0);

        // The platinum point of the old candela: 2,042 K is about 600,000 nits.
        settings = { MaterialEmissionMode::TemperaturePhysical, 2042.0f, 1.0f };
        const ResolvedTemperatureEmission platinum = resolveTemperatureEmission(settings,
            glm::vec3(0.0f), 0.0f, Color::DefaultObserver);
        CHECK(near(platinum.requestedNits, 600'000.0f, 3'000.0f));
        CHECK(near(platinum.strength, 60.0f, 0.3f));

        // Hotter than the scene target can hold: limited, and reported at compile.
        settings = { MaterialEmissionMode::TemperaturePhysical, 6500.0f, 1.0f };
        const ResolvedTemperatureEmission hot = resolveTemperatureEmission(settings,
            glm::vec3(0.0f), 0.0f, Color::DefaultObserver);
        CHECK(hot.limited && hot.strength == MaximumSceneEmissionLuminance);
        CHECK(hot.requestedNits * EmissionNitsToScene > MaximumSceneEmissionLuminance);
        const MaterialCompileResult limited = compileSourceMaterial(sourceMaterial(
            { { "mode", 2 }, { "temperature", 6500.0 } }));
        CHECK(limited.succeeded());
        bool reported = false;
        for (const auto& diagnostic : limited.diagnostics)
            reported = reported || diagnostic.code == "MATERIAL_EMISSION_LIMITED";
        CHECK(reported);
        // No channel can overflow a 16-bit float target across the whole range.
        for (float kelvin = 1000.0f; kelvin <= 40000.0f; kelvin *= 1.1f) {
            for (const Color::StandardObserver observer : {
                    Color::StandardObserver::Cie1931TwoDegree,
                    Color::StandardObserver::Cie2015TwoDegree }) {
                settings = { MaterialEmissionMode::TemperaturePhysical, kelvin, 1.0f };
                const ResolvedTemperatureEmission r = resolveTemperatureEmission(settings,
                    glm::vec3(0.0f), 0.0f, observer);
                const glm::vec3 scene = r.colorAcesCg * r.strength;
                CHECK(scene.r < 65'000.0f && scene.g < 65'000.0f && scene.b < 65'000.0f);
            }
        }
        return true;
    }

    bool testCookedRecord() {
        const auto compiled = compile({ { "mode", 2 }, { "temperature", 3200.0 },
            { "emissivity", 0.25 } });
        CHECK(compiled);
        const std::vector<std::byte> bytes = serializeCompiledMaterial(*compiled);
        const CompiledMaterialReadResult read = readCompiledMaterial(bytes);
        CHECK(read.valid());
        CHECK(read.material->standard.emission == compiled->standard.emission);
        CHECK(read.material->contentHash == compiled->contentHash);
        CHECK(serializeCompiledMaterial(*read.material) == bytes);
        // The block is 13 bytes after the record a material without it writes.
        const std::vector<std::byte> plain = serializeCompiledMaterial(*compile());
        CHECK(bytes.size() == plain.size() + 13);
        CHECK(readCompiledMaterial(plain).valid());
        CHECK(readCompiledMaterial(plain).material->standard.emission.isDefault());
        // A truncated block is rejected (the checksum fails first; so is a short one).
        std::vector<std::byte> truncated(bytes.begin(), bytes.end() - 4);
        CHECK(!readCompiledMaterial(truncated).valid());
        return true;
    }

    bool testObserver() {
        const auto compiled = compile({ { "mode", 1 }, { "temperature", 3000.0 } });
        CHECK(compiled);
        PackedGpuMaterial packed = pack(compiled);
        const PackedGpuMaterial under1931 = packed;
        const PackedGpuMaterial under2015 = pack(compiled,
            Color::StandardObserver::Cie2015TwoDegree);
        CHECK((under2015.featureFlags & MaterialFeaturePackedEmissionCie2015) != 0);
        CHECK(std::memcmp(&under1931, &under2015, sizeof(PackedGpuMaterial)) != 0);
        // Moving a packed record between observers gives exactly the record packed
        // under the other one, and is a no-op when already there.
        CHECK(!applyMaterialEmissionObserver(packed, Color::StandardObserver::Cie1931TwoDegree));
        CHECK(applyMaterialEmissionObserver(packed, Color::StandardObserver::Cie2015TwoDegree));
        CHECK(std::memcmp(&packed, &under2015, sizeof(PackedGpuMaterial)) == 0);
        CHECK(!applyMaterialEmissionObserver(packed, Color::StandardObserver::Cie2015TwoDegree));
        CHECK(applyMaterialEmissionObserver(packed, Color::StandardObserver::Cie1931TwoDegree));
        CHECK(std::memcmp(&packed, &under1931, sizeof(PackedGpuMaterial)) == 0);
        // The brightness is the same under both.
        CHECK(under1931.emissiveFactorStrength[3] == under2015.emissiveFactorStrength[3]);
        return true;
    }

    bool testEdits() {
        const std::string prefix = std::string("/extensions/") + Extension + "/";
        const auto patch = [&](Json values) {
            return Json{ { "schema_version", 1 }, { "values", std::move(values) } };
        };
        // The edit applies to an imported material that never had the extension.
        const SourceMaterial edited = withMaterialAuthoringPatch(sourceMaterial(), patch({
            { prefix + "mode", 2 }, { prefix + "temperature", 1800.0 },
            { prefix + "emissivity", 0.5 } }));
        const MaterialCompileResult compiled = compileSourceMaterial(edited);
        CHECK(compiled.succeeded());
        CHECK(compiled.material->standard.emission ==
            (MaterialEmissionSettings{ MaterialEmissionMode::TemperaturePhysical, 1800.0f, 0.5f }));
        // The same edit on the glTF material JSON, as the cook applies it.
        Json material{ { "emissiveFactor", { 1.0, 1.0, 1.0 } } };
        applyMaterialAuthoringPatch(material, patch({ { prefix + "mode", 1 },
            { prefix + "temperature", 5600.0 } }));
        CHECK(material["extensions"][Extension]["mode"] == 1);
        CHECK(material["extensions"][Extension]["temperature"] == 5600.0);

        const auto rejected = [&](Json values) {
            try { validateMaterialAuthoringPatch(patch(std::move(values))); }
            catch (const std::exception&) { return true; }
            return false;
        };
        CHECK(rejected({ { prefix + "mode", 3 } }));
        CHECK(rejected({ { prefix + "mode", 1.5 } }));
        CHECK(rejected({ { prefix + "temperature", 999.0 } }));
        CHECK(rejected({ { prefix + "temperature", 40001.0 } }));
        CHECK(rejected({ { prefix + "emissivity", 1.5 } }));
        CHECK(!rejected({ { prefix + "mode", 2 }, { prefix + "temperature", 1000.0 },
            { prefix + "emissivity", 0.0 } }));
        // The compiler rejects what the edit layer cannot have produced.
        CHECK(!compileSourceMaterial(sourceMaterial({ { "mode", 1 },
            { "temperature", 500.0 } })).succeeded());
        CHECK(!compileSourceMaterial(sourceMaterial({ { "mode", 7 } })).succeeded());
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "off is absent", testOffIsAbsent },
        { "colour only", testColourOnly },
        { "physical", testPhysical },
        { "cooked record", testCookedRecord },
        { "observer", testObserver },
        { "material edits", testEdits },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
