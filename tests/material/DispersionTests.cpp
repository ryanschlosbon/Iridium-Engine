// M9d D6: raster dispersion (material/Dispersion.h).
//   - The index of refraction follows glTF KHR_materials_dispersion: the material's
//     index at the d line, and an F-to-C spread of (n - 1) * dispersion / 20.
//   - The colour weights of a sample set average to white over the offset, for any
//     sample count and both observers, and a band of the spectrum weighs what the
//     spectral reference integrator says it weighs.
//   - The offset is fixed without temporal jitter.
//   - Project settings (switch, strength, sample counts, observer) resolve into the
//     packed record, and the defaults leave it bit-identical.
#include "material/Dispersion.h"
#include "material/MaterialRuntime.h"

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

    bool testIndex() {
        // Crown glass, diamond, and an exaggerated value.
        for (const auto [ior, dispersion] : { std::pair{ 1.5f, 0.33f }, std::pair{ 2.42f, 0.36f },
                std::pair{ 1.5f, 4.0f } }) {
            const float d = dispersionIor(ior, dispersion, 587.56f);
            const float f = dispersionIor(ior, dispersion, 486.13f);
            const float c = dispersionIor(ior, dispersion, 656.27f);
            CHECK(std::abs(d - ior) < 1.0e-4f * dispersion + 1.0e-6f);
            const float spread = (ior - 1.0f) * dispersion / 20.0f;
            CHECK(std::abs((f - c) - spread) < 1.0e-3f * spread + 1.0e-6f);
            CHECK(f > d && d > c);
        }
        // No dispersion: one index. Never below one.
        for (const float wavelength : { 380.0f, 550.0f, 730.0f }) {
            CHECK(dispersionIor(1.5f, 0.0f, wavelength) == 1.5f);
            CHECK(dispersionIor(1.01f, 60.0f, wavelength) >= 1.0f);
        }
        CHECK(dispersionIor(1.01f, 60.0f, 730.0f) == 1.0f);
        return true;
    }

    bool testWeights() {
        for (const Color::StandardObserver observer : Observers) {
            for (const int count : { 1, 2, 3, 4, 8, 64 }) {
                glm::dvec3 mean(0.0);
                constexpr int Offsets = 2048;
                for (int step = 0; step < Offsets; ++step) {
                    const float offset = (static_cast<float>(step) + 0.5f) / Offsets;
                    for (int index = 0; index < count; ++index) {
                        const float wavelength = dispersionWavelength(index, count, offset);
                        CHECK(wavelength >= DispersionData::FirstNm &&
                            wavelength <= DispersionData::LastNm);
                        mean += glm::dvec3(dispersionWeight(wavelength, count, observer));
                    }
                }
                mean /= static_cast<double>(Offsets);
                for (int channel = 0; channel < 3; ++channel)
                    CHECK(std::abs(mean[channel] - 1.0) < 1.0e-3);
            }
            // A band of the spectrum against the reference integrator: glass that
            // passes only that band, under D65.
            for (const auto [first, last] : { std::pair{ 400.0, 500.0 }, std::pair{ 500.0, 600.0 },
                    std::pair{ 600.0, 700.0 }, std::pair{ 380.0, 730.0 } }) {
                const Color::Vec3 reference = Color::integrateFactorToAcesCg(
                    [=](double wavelength) {
                        return wavelength >= first && wavelength < last ? 1.0 : 0.0; },
                    Color::D65Spectrum{}, observer);
                glm::dvec3 band(0.0);
                constexpr int Steps = 4096;
                for (int step = 0; step < Steps; ++step) {
                    const double wavelength = first + (step + 0.5) * (last - first) / Steps;
                    // One sample of a set of one carries the whole range's width.
                    band += glm::dvec3(dispersionWeight(static_cast<float>(wavelength), 1,
                        observer)) * ((last - first) / Steps) /
                        static_cast<double>(DispersionData::LastNm - DispersionData::FirstNm);
                }
                for (int channel = 0; channel < 3; ++channel)
                    CHECK(std::abs(band[channel] -
                        reference[static_cast<std::size_t>(channel)]) < 0.012);
            }
        }
        return true;
    }

    bool testOffset() {
        // No jitter: one fixed pattern, whatever the pixel or frame.
        CHECK(dispersionOffset({ 10.5f, 20.5f }, 0u, false) == 0.5f);
        CHECK(dispersionOffset({ 999.5f, 3.5f }, 77u, false) == 0.5f);
        // Jitter: in range, different between neighbours and between frames.
        const float a = dispersionOffset({ 10.5f, 20.5f }, 3u, true);
        const float b = dispersionOffset({ 11.5f, 20.5f }, 3u, true);
        const float c = dispersionOffset({ 10.5f, 20.5f }, 4u, true);
        for (const float value : { a, b, c }) CHECK(value >= 0.0f && value < 1.0f);
        CHECK(std::abs(a - b) > 1.0e-3f && std::abs(a - c) > 1.0e-3f);
        // Anywhere inside a pixel is the same pixel.
        CHECK(dispersionOffset({ 10.1f, 20.9f }, 3u, true) == a);
        return true;
    }

    bool testProjectSettings() {
        PackedGpuMaterial material{};
        material.featureFlags = MaterialFeatureDispersion;
        material.complexLobeCount = 2;
        material.complexLobes[0].type = static_cast<uint32_t>(ComplexLobeType::VolumeTransmission);
        material.complexLobes[0].parameters = { 0.1f, 2.0f, 1.0f, 0.9f, 0.8f, 0.0f };
        material.complexLobes[1].type = static_cast<uint32_t>(ComplexLobeType::Dispersion);
        material.complexLobes[1].parameters = { 0.4f, 0.4f,
            static_cast<float>(DispersionDefaultSamples),
            static_cast<float>(DispersionDefaultStaticSamples), 0.0f, 0.0f };
        const PackedGpuMaterial packed = material;

        // The defaults change nothing.
        CHECK(!applyMaterialProjectSettings(material, {}));
        CHECK(std::memcmp(&material, &packed, sizeof(PackedGpuMaterial)) == 0);

        // Strength scales the dispersion and keeps the authored value.
        CHECK(applyMaterialProjectSettings(material, { .dispersionStrength = 0.5f }));
        CHECK(material.complexLobes[1].parameters[0] == 0.2f);
        CHECK(material.complexLobes[1].parameters[1] == 0.4f);
        CHECK(material.complexLobes[0].parameters == packed.complexLobes[0].parameters);
        CHECK(!applyMaterialProjectSettings(material, { .dispersionStrength = 0.5f }));
        // Off is zero dispersion: the shader makes its single lookup.
        CHECK(applyMaterialProjectSettings(material, { .dispersionStrength = 0.0f }));
        CHECK(material.complexLobes[1].parameters[0] == 0.0f);
        // Sample counts, clamped to the shader's limit; the observer is a feature bit.
        CHECK(applyMaterialProjectSettings(material, {
            .observer = Color::StandardObserver::Cie2015TwoDegree,
            .dispersionSamples = 2, .dispersionStaticSamples = 1000 }));
        CHECK(material.complexLobes[1].parameters[0] == 0.4f);
        CHECK(material.complexLobes[1].parameters[2] == 2.0f);
        CHECK(material.complexLobes[1].parameters[3] ==
            static_cast<float>(DispersionMaximumSamples));
        CHECK((material.featureFlags & MaterialFeaturePackedSpectralCie2015) != 0);
        // The thin-film diagnostic never marks a material without a film.
        CHECK(applyMaterialProjectSettings(material, { .thinFilmLegacyCosine = true }));
        CHECK((material.featureFlags & MaterialFeaturePackedThinFilmLegacyCosine) == 0);
        // Back to the defaults: exactly the record that was packed.
        applyMaterialProjectSettings(material, {});
        CHECK(std::memcmp(&material, &packed, sizeof(PackedGpuMaterial)) == 0);

        // A material without dispersion is never touched.
        PackedGpuMaterial plain{};
        const PackedGpuMaterial plainBefore = plain;
        CHECK(!applyMaterialProjectSettings(plain, {
            .dispersionStrength = 0.25f, .dispersionSamples = 9 }));
        CHECK(std::memcmp(&plain, &plainBefore, sizeof(PackedGpuMaterial)) == 0);
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "index of refraction", testIndex },
        { "colour weights", testWeights },
        { "sample offset", testOffset },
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
