// M9d D7: perceived brightness (renderer/color/PerceivedBrightness.h) and emissive
// balance (material/MaterialRuntime.h).
//   - Neutral colours are exactly 1, at any level; black and negative input are safe.
//   - The factor depends on chromaticity alone, grows with saturation, is largest
//     for blue and red and smallest near yellow, and stays within its stated limits.
//   - The matrix is the ACEScg matrix of ColorScience.
//   - The comparison models leave a neutral colour unchanged and agree in direction.
//   - Emissive balance divides an emitter's strength by its colour's factor, keeps
//     the authored strength, restores the packed record exactly when turned off, and
//     leaves emission from temperature alone.
#include "material/MaterialRuntime.h"
#include "renderer/color/PerceivedBrightness.h"
#include "renderer/color/SceneColor.h"

#include <cmath>
#include <cstring>
#include <iostream>

namespace {

    using namespace Iridium;
    using Color::Vec3;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    Vec3 rec709(double r, double g, double b) {
        return Color::toVec3(Color::linearSrgbToAcesCg({ static_cast<float>(r),
            static_cast<float>(g), static_cast<float>(b) }));
    }

    bool testFactor() {
        for (const double level : { 1.0e-6, 0.18, 1.0, 500.0 })
            CHECK(Color::perceivedBrightnessFactor({ level, level, level }) == 1.0);
        CHECK(Color::perceivedBrightnessFactor({ 0.0, 0.0, 0.0 }) == 1.0);
        CHECK(Color::perceivedBrightnessFactor({ -1.0, -2.0, -0.5 }) == 1.0);
        // Chromaticity alone: scaling a colour does not change its factor.
        const Vec3 blue = rec709(0.0, 0.0, 1.0);
        const double blueFactor = Color::perceivedBrightnessFactor(blue);
        CHECK(std::abs(Color::perceivedBrightnessFactor(
            { blue[0] * 37.0, blue[1] * 37.0, blue[2] * 37.0 }) - blueFactor) < 1.0e-9);
        // The published shape: blue and red look much brighter than their luminance,
        // green somewhat, yellow hardly.
        const double red = Color::perceivedBrightnessFactor(rec709(1.0, 0.0, 0.0));
        const double green = Color::perceivedBrightnessFactor(rec709(0.0, 1.0, 0.0));
        const double yellow = Color::perceivedBrightnessFactor(rec709(1.0, 1.0, 0.0));
        CHECK(blueFactor > red && red > green && green > yellow && yellow > 1.0);
        CHECK(blueFactor > 2.0 && blueFactor < 2.7);
        CHECK(red > 1.7 && red < 2.2);
        CHECK(yellow < 1.25);
        // Grows with saturation along a hue.
        double previous = 1.0;
        for (int step = 1; step <= 10; ++step) {
            const double white = 1.0 - step / 10.0;
            const double value = Color::perceivedBrightnessFactor(rec709(white, white, 1.0));
            CHECK(value > previous);
            previous = value;
        }
        // Within the limits over the whole ACEScg cube, corners included.
        for (int r = 0; r <= 8; ++r)
            for (int g = 0; g <= 8; ++g)
                for (int b = 0; b <= 8; ++b) {
                    const double value = Color::perceivedBrightnessFactor(
                        { r / 8.0, g / 8.0, b / 8.0 });
                    CHECK(value >= Color::PerceivedBrightnessMinimum &&
                        value <= Color::PerceivedBrightnessMaximum);
                }
        // Strength: 0 is luminance alone, 1 the factor, between a power of it.
        CHECK(Color::perceivedBrightnessFactor(blue, 0.0) == 1.0);
        CHECK(Color::perceivedBrightnessFactor(blue, 1.0) == blueFactor);
        CHECK(std::abs(Color::perceivedBrightnessFactor(blue, 0.5) - std::sqrt(blueFactor)) < 1.0e-9);
        return true;
    }

    bool testMatrix() {
        const Color::Mat3 reference = Color::rgbToXyzMatrix(Color::Primaries::Ap1);
        for (std::size_t row = 0; row < 3; ++row)
            for (std::size_t column = 0; column < 3; ++column)
                CHECK(std::abs(reference.rows[row][column] -
                    Color::PerceivedBrightnessAp1ToXyz.rows[row][column]) < 2.0e-6);
        return true;
    }

    bool testComparisonModels() {
        const Vec3 white{ 0.9505, 1.0, 1.089 };
        const Vec3 grey{ 0.9505 * 0.4, 0.4, 1.089 * 0.4 };
        CHECK(std::abs(Color::lightnessModelFactor(Color::fairchildPirrottaLightness, grey, white) - 1.0) < 1.0e-9);
        CHECK(std::abs(Color::lightnessModelFactor(Color::highGreenNussbaumLightness, grey, white) - 1.0) < 1.0e-9);
        // A saturated blue of the same luminance looks lighter in both.
        const Vec3 blue{ 0.30, 0.20, 1.20 };
        CHECK(Color::lightnessModelFactor(Color::fairchildPirrottaLightness, blue, white) > 1.2);
        CHECK(Color::lightnessModelFactor(Color::highGreenNussbaumLightness, blue, white) > 1.2);
        return true;
    }

    bool testEmissiveBalance() {
        PackedGpuMaterial material{};
        material.emissiveFactorStrength = { 0.0f, 0.0f, 1.0f, 4.0f };   // a blue emitter
        material.surfaceParameters = { 1.0f, 0.5f, 0.0f, 0.0f };
        const PackedGpuMaterial packed = material;

        CHECK(!applyMaterialProjectSettings(material, {}));
        CHECK(std::memcmp(&material, &packed, sizeof(PackedGpuMaterial)) == 0);

        const double factor = Color::perceivedBrightnessFactor(rec709(0.0, 0.0, 1.0));
        CHECK(applyMaterialProjectSettings(material, { .emissiveBalance = 1.0f }));
        CHECK(std::abs(material.emissiveFactorStrength[3] - 4.0 / factor) < 1.0e-5);
        CHECK(material.surfaceParameters[3] == 4.0f);
        CHECK((material.featureFlags & MaterialFeaturePackedEmissiveBalance) != 0);
        CHECK(material.emissiveFactorStrength[0] == 0.0f && material.emissiveFactorStrength[2] == 1.0f);
        CHECK(!applyMaterialProjectSettings(material, { .emissiveBalance = 1.0f }));
        CHECK(unpackGpuMaterial(material).values.emissiveStrength == 4.0f);
        // Half strength: from the authored value, not from the balanced one.
        CHECK(applyMaterialProjectSettings(material, { .emissiveBalance = 0.5f }));
        CHECK(std::abs(material.emissiveFactorStrength[3] - 4.0 / std::sqrt(factor)) < 1.0e-5);
        // Off: exactly the record that was packed.
        CHECK(applyMaterialProjectSettings(material, {}));
        CHECK(std::memcmp(&material, &packed, sizeof(PackedGpuMaterial)) == 0);

        // A white emitter, a material that does not glow, and emission from
        // temperature are never touched.
        for (int kind = 0; kind < 3; ++kind) {
            PackedGpuMaterial other{};
            other.emissiveFactorStrength = { 1.0f, 1.0f, 1.0f, kind == 1 ? 0.0f : 3.0f };
            if (kind == 1) other.emissiveFactorStrength = { 0.0f, 0.0f, 1.0f, 0.0f };
            if (kind == 2) {
                other.emissiveFactorStrength = { 0.2f, 0.3f, 1.0f, 3.0f };
                other.featureFlags = MaterialFeaturePackedEmissionTemperature;
                other.surfaceParameters[2] = 12000.0f;
            }
            const PackedGpuMaterial before = other;
            CHECK(!applyMaterialProjectSettings(other, { .emissiveBalance = 1.0f }));
            CHECK(std::memcmp(&other, &before, sizeof(PackedGpuMaterial)) == 0);
        }
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "factor", testFactor },
        { "ACEScg matrix", testMatrix },
        { "comparison models", testComparisonModels },
        { "emissive balance", testEmissiveBalance },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
