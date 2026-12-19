// M9d D5: spectral thin-film interference (material/ThinFilm.h).
//   - The model stays within a stated distance of the spectral reference (the exact
//     Airy formula at every nanometre, material/ThinFilmReference.h) over thickness,
//     angle, film index and base reflectance, under both observers.
//   - Limits that must hold exactly: no film is the bare base; a film with the
//     base's index is one interface.
//   - The CPU material twin uses the model, at the film's maximum thickness, and a
//     factor of zero is bit-identical to no film.
//   - Project settings (strength, model, observer) resolve into the packed record.
#include "material/ComplexMaterialShading.h"
#include "material/MaterialRuntime.h"
#include "material/ThinFilm.h"
#include "material/ThinFilmReference.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>

namespace {

    using namespace Iridium;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    constexpr std::array Observers{ Color::StandardObserver::Cie1931TwoDegree,
        Color::StandardObserver::Cie2015TwoDegree };

    double error(const Color::Vec3& truth, glm::vec3 value) {
        double result = 0.0;
        for (size_t c = 0; c < 3; ++c)
            result = (std::max)(result, std::abs(static_cast<double>(value[static_cast<int>(c)]) - truth[c]));
        return result;
    }

    double fresnel(double n1, double n2) {
        const double r = (n1 - n2) / (n1 + n2);
        return r * r;
    }

    bool testAgainstReference() {
        for (const Color::StandardObserver observer : Observers) {
            double worst = 0.0, sum = 0.0, worstDielectric = 0.0;
            size_t count = 0;
            for (const double ior : { 1.2, 1.33, 1.5, 1.8, 2.2 })
                for (const double cosine : { 1.0, 0.9, 0.7, 0.5, 0.3, 0.1 })
                    for (const double f0 : { 0.02, 0.04, 0.1, 0.3, 0.6, 0.9, 0.98 })
                        for (double thickness = 0.0; thickness <= 2000.0; thickness += 50.0) {
                            const double e = error(
                                ThinFilmReference::reflectance(ior, thickness, cosine, f0, observer),
                                thinFilmReflectance(static_cast<float>(ior),
                                    static_cast<float>(thickness), static_cast<float>(cosine),
                                    glm::vec3(static_cast<float>(f0)), observer));
                            worst = (std::max)(worst, e);
                            if (f0 <= 0.1) worstDielectric = (std::max)(worstDielectric, e);
                            sum += e;
                            ++count;
                        }
            std::cout << "  " << Color::standardObserverName(observer) << ": largest error "
                << worst << ", over a dielectric base " << worstDielectric << ", mean "
                << sum / static_cast<double>(count) << " (" << count << " cases)\n";
            // Measured: 0.017 at worst (grazing over metal), 0.0022 over a dielectric
            // base, 0.0004 on average.
            CHECK(worst < 0.02);
            CHECK(worstDielectric < 0.004);
            CHECK(sum / static_cast<double>(count) < 0.0008);
        }
        return true;
    }

    bool testLimits() {
        for (const Color::StandardObserver observer : Observers) {
            // No film: the bare base, at normal incidence its F0 exactly.
            for (const float f0 : { 0.02f, 0.04f, 0.3f, 0.9f }) {
                const glm::vec3 bare = thinFilmReflectance(1.5f, 0.0f, 1.0f, glm::vec3(f0), observer);
                for (int c = 0; c < 3; ++c) CHECK(std::abs(bare[c] - f0) < 2.0e-5f);
            }
            // A film with the base's index: the single air-to-film interface.
            const float baseF0 = static_cast<float>(fresnel(1.0, 1.5));
            for (const float thickness : { 100.0f, 400.0f, 1500.0f }) {
                const glm::vec3 matched = thinFilmReflectance(1.5f, thickness, 1.0f,
                    glm::vec3(baseF0), observer);
                for (int c = 0; c < 3; ++c) CHECK(std::abs(matched[c] - baseF0) < 2.0e-4f);
            }
            // A film index of 1 is no film.
            const glm::vec3 air = thinFilmReflectance(1.0f, 500.0f, 0.8f, glm::vec3(0.04f), observer);
            const glm::vec3 none = thinFilmReflectance(1.0f, 0.0f, 0.8f, glm::vec3(0.04f), observer);
            for (int c = 0; c < 3; ++c) CHECK(std::abs(air[c] - none[c]) < 1.0e-6f);
            // A thick film shows no colour: the incoherent sum of its reflections.
            const glm::vec3 thick = thinFilmReflectance(1.5f, 50'000.0f, 1.0f, glm::vec3(0.3f), observer);
            CHECK(std::abs(thick.r - thick.g) < 1.0e-4f && std::abs(thick.g - thick.b) < 1.0e-4f);
            // A quarter-wave film of the right index is an anti-reflection coating:
            // darker than the bare base, and coloured.
            const glm::vec3 coated = thinFilmReflectance(1.23f, 112.0f, 1.0f, glm::vec3(0.04f), observer);
            CHECK(coated.g < 0.01f && coated.g < coated.r && coated.g < coated.b);
            // A coloured base keeps its channels apart.
            const glm::vec3 gold = thinFilmReflectance(1.4f, 0.0f, 1.0f,
                glm::vec3(1.0f, 0.71f, 0.29f), observer);
            CHECK(gold.r > gold.g && gold.g > gold.b);
        }
        // The response to no path difference is white, and it decays.
        for (const Color::StandardObserver observer : Observers) {
            const glm::vec3 white = thinFilmSensitivity(0.0f, observer);
            for (int c = 0; c < 3; ++c) CHECK(std::abs(white[c] - 1.0f) < 1.0e-5f);
            const glm::vec3 far = thinFilmSensitivity(20'000.0f, observer);
            for (int c = 0; c < 3; ++c) CHECK(std::abs(far[c]) < 1.0e-4f);
        }
        // The Schlick inversion: the curve through the result returns the reflectance.
        for (const float cosine : { 1.0f, 0.8f, 0.5f, 0.3f }) {
            const glm::vec3 reflectance(0.3f, 0.2f, 0.6f);
            const glm::vec3 f0 = thinFilmSchlickF0(reflectance, glm::vec3(1.0f), cosine);
            const glm::vec3 back = materialFresnelSchlick(f0, glm::vec3(1.0f), cosine);
            for (int c = 0; c < 3; ++c) CHECK(std::abs(back[c] - reflectance[c]) < 1.0e-5f);
        }
        // A reflectance below what any F0 gives at that angle clamps to F0 = 0.
        CHECK(thinFilmSchlickF0(glm::vec3(0.1f), glm::vec3(1.0f), 0.3f) == glm::vec3(0.0f));
        return true;
    }

    bool testMaterialTwin() {
        ComplexShadingInputs inputs{};
        inputs.f0 = glm::vec3(0.04f);
        inputs.perceptualRoughness = 0.3f;
        inputs.view = glm::normalize(glm::vec3(0.3f, 0.0f, 1.0f));
        inputs.light = glm::normalize(glm::vec3(-0.2f, 0.1f, 1.0f));
        const auto shade = [&](const IridescenceLobe& lobe, const ComplexShadingInputs& in) {
            const ComplexLobeRecord record{ ComplexLobeType::Iridescence,
                "KHR_materials_iridescence", lobe };
            return evaluateComplexMaterial(in, std::span<const ComplexLobeRecord>(&record, 1))
                .reflectionBrdf;
        };
        const glm::vec3 base = evaluateComplexMaterial(inputs, {}).reflectionBrdf;
        // A factor of zero is bit-identical to no film.
        const glm::vec3 off = shade(IridescenceLobe{ 0.0f, 1.3f, 100.0f, 400.0f, 0u }, inputs);
        CHECK(std::memcmp(&off, &base, sizeof(glm::vec3)) == 0);
        // The film changes the reflection, and by colour.
        const glm::vec3 film = shade(IridescenceLobe{ 1.0f, 1.3f, 100.0f, 400.0f, 0u }, inputs);
        CHECK(glm::distance(film, base) > 1.0e-3f);
        CHECK(std::abs(film.r / film.g - base.r / base.g) > 0.05f);
        // Without a thickness texture the film is at its maximum thickness (glTF):
        // the minimum does not matter.
        const glm::vec3 otherMinimum = shade(IridescenceLobe{ 1.0f, 1.3f, 300.0f, 400.0f, 0u }, inputs);
        CHECK(std::memcmp(&film, &otherMinimum, sizeof(glm::vec3)) == 0);
        const glm::vec3 otherMaximum = shade(IridescenceLobe{ 1.0f, 1.3f, 100.0f, 550.0f, 0u }, inputs);
        CHECK(glm::distance(film, otherMaximum) > 1.0e-4f);
        // The observer and the diagnostic model both change it.
        ComplexShadingInputs other = inputs;
        other.observer = Color::StandardObserver::Cie2015TwoDegree;
        CHECK(glm::distance(shade(IridescenceLobe{ 1.0f, 1.3f, 100.0f, 400.0f, 0u }, other), film) > 1.0e-6f);
        other = inputs;
        other.thinFilmLegacyCosine = true;
        CHECK(glm::distance(shade(IridescenceLobe{ 1.0f, 1.3f, 100.0f, 400.0f, 0u }, other), film) > 1.0e-3f);
        return true;
    }

    bool testProjectSettings() {
        PackedGpuMaterial material{};
        material.featureFlags = MaterialFeatureIridescence;
        material.complexLobeCount = 2;
        material.complexLobes[0].type = static_cast<uint32_t>(ComplexLobeType::Clearcoat);
        material.complexLobes[0].parameters = { 0.8f, 0.2f, 1.0f, 0.0f, 0.5f, 0.0f };
        material.complexLobes[1].type = static_cast<uint32_t>(ComplexLobeType::Iridescence);
        material.complexLobes[1].parameters = { 0.6f, 1.3f, 100.0f, 400.0f, 0.6f, 0.0f };
        const PackedGpuMaterial packed = material;

        // The defaults change nothing.
        CHECK(!applyMaterialProjectSettings(material, {}));
        CHECK(std::memcmp(&material, &packed, sizeof(PackedGpuMaterial)) == 0);

        // Strength scales the film's factor and keeps the authored one; other lobes
        // are untouched.
        CHECK(applyMaterialProjectSettings(material, { .thinFilmStrength = 0.5f }));
        CHECK(material.complexLobes[1].parameters[0] == 0.3f);
        CHECK(material.complexLobes[1].parameters[4] == 0.6f);
        CHECK(material.complexLobes[0].parameters == packed.complexLobes[0].parameters);
        CHECK(!applyMaterialProjectSettings(material, { .thinFilmStrength = 0.5f }));
        // Off is a factor of zero: the shader skips the lobe.
        CHECK(applyMaterialProjectSettings(material, { .thinFilmStrength = 0.0f }));
        CHECK(material.complexLobes[1].parameters[0] == 0.0f);
        // The model and the observer are feature bits.
        CHECK(applyMaterialProjectSettings(material, {
            .observer = Color::StandardObserver::Cie2015TwoDegree,
            .thinFilmLegacyCosine = true }));
        CHECK((material.featureFlags & MaterialFeaturePackedThinFilmLegacyCosine) != 0);
        CHECK((material.featureFlags & MaterialFeaturePackedSpectralCie2015) != 0);
        CHECK(material.complexLobes[1].parameters[0] == 0.6f);
        // Back to the defaults: exactly the record that was packed.
        CHECK(applyMaterialProjectSettings(material, {}));
        CHECK(std::memcmp(&material, &packed, sizeof(PackedGpuMaterial)) == 0);

        // A material without a film is never touched.
        PackedGpuMaterial plain{};
        const PackedGpuMaterial plainBefore = plain;
        CHECK(!applyMaterialProjectSettings(plain, {
            .observer = Color::StandardObserver::Cie2015TwoDegree,
            .thinFilmStrength = 0.25f, .thinFilmLegacyCosine = true }));
        CHECK(std::memcmp(&plain, &plainBefore, sizeof(PackedGpuMaterial)) == 0);
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "model against the spectral reference", testAgainstReference },
        { "exact limits", testLimits },
        { "material twin", testMaterialTwin },
        { "project settings", testProjectSettings },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
