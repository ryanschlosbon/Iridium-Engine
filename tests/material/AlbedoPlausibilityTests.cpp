// M9d D3: the albedo check's limits and classification (material/AlbedoPlausibility.h,
// the CPU twin of include/albedo_plausibility.glsl).
#include "material/AlbedoPlausibility.h"
#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"

#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

    using namespace Iridium;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "check failed: " #condition " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

    bool testLimits() {
        // The Substance PBR Guide's sRGB code values, decoded.
        CHECK(near(kAlbedoDarkLimit, Color::decodeSrgb(30.0 / 255.0), 1.0e-6));
        CHECK(near(kAlbedoDarkStrictLimit, Color::decodeSrgb(50.0 / 255.0), 1.0e-6));
        CHECK(near(kAlbedoBrightLimit, Color::decodeSrgb(240.0 / 255.0), 1.0e-6));
        CHECK(near(kMetalReflectanceLimit, Color::decodeSrgb(180.0 / 255.0), 1.0e-6));
        // ACEScg luminance: the Y row of the AP1 primary matrix; white is 1.
        const Color::Vec3 weights = Color::rgbToXyzMatrix(Color::Primaries::Ap1).rows[1];
        for (int c = 0; c < 3; ++c) CHECK(near(kAcesCgLuminanceWeights[c], weights[c], 1.0e-7));
        CHECK(near(acesCgLuminance(glm::vec3(1.0f)), 1.0, 1.0e-6));
        return true;
    }

    bool testClassification() {
        using enum AlbedoPlausibility;
        // Non-metals.
        CHECK(classifyAlbedo(0.0f, 0.04f, false) == TooDark);
        CHECK(classifyAlbedo(0.012f, 0.04f, false) == TooDark);
        CHECK(classifyAlbedo(0.02f, 0.04f, false) == DarkerThanStrict);
        CHECK(classifyAlbedo(0.04f, 0.04f, false) == InRange);      // charcoal
        CHECK(classifyAlbedo(0.18f, 0.04f, false) == InRange);
        CHECK(classifyAlbedo(0.87f, 0.04f, false) == InRange);      // fresh snow
        CHECK(classifyAlbedo(0.9f, 0.04f, false) == TooBright);
        CHECK(classifyAlbedo(1.0f, 0.04f, false) == TooBright);
        // Metals are judged on reflectance alone.
        CHECK(classifyAlbedo(0.0f, 0.9f, true) == InRange);         // silver
        CHECK(classifyAlbedo(0.0f, 0.46f, true) == InRange);
        CHECK(classifyAlbedo(0.0f, 0.3f, true) == MetalTooDark);

        // In range shows the luminance as grey; flags are saturated colours.
        CHECK(albedoPlausibilityColor(0.18f, 0.04f, false) == glm::vec3(0.18f));
        CHECK(albedoPlausibilityColor(0.0f, 0.9f, true) == glm::vec3(0.9f));
        CHECK(albedoPlausibilityColor(0.0f, 0.04f, false) == glm::vec3(0.0f, 0.1f, 1.0f));
        CHECK(albedoPlausibilityColor(0.02f, 0.04f, false) == glm::vec3(0.0f, 0.25f, 0.3f));
        CHECK(albedoPlausibilityColor(1.0f, 0.04f, false) == glm::vec3(1.0f, 0.0f, 0.0f));
        CHECK(albedoPlausibilityColor(0.0f, 0.3f, true) == glm::vec3(1.0f, 0.45f, 0.0f));

        // G-buffer: a high F0 is metal (its diffuse is black and not judged); a
        // dielectric F0 leaves the diffuse albedo to be judged.
        CHECK(albedoPlausibilityFromGBuffer(glm::vec3(0.0f), glm::vec3(0.95f)) ==
            glm::vec3(acesCgLuminance(glm::vec3(0.95f))));
        CHECK(albedoPlausibilityFromGBuffer(glm::vec3(0.0f), glm::vec3(0.3f)) ==
            glm::vec3(1.0f, 0.45f, 0.0f));
        CHECK(albedoPlausibilityFromGBuffer(glm::vec3(0.5f), glm::vec3(0.04f)) ==
            glm::vec3(acesCgLuminance(glm::vec3(0.5f))));
        CHECK(albedoPlausibilityFromGBuffer(glm::vec3(0.0f), glm::vec3(0.04f)) ==
            glm::vec3(0.0f, 0.1f, 1.0f));
        // Material: metalness decides. A saturated colour is judged on luminance, so
        // a pure red albedo is not flagged for its dark channels.
        CHECK(albedoPlausibilityFromMaterial(glm::vec3(0.6f, 0.05f, 0.05f), 0.0f).x ==
            acesCgLuminance(glm::vec3(0.6f, 0.05f, 0.05f)));
        CHECK(albedoPlausibilityFromMaterial(glm::vec3(0.3f), 1.0f) ==
            glm::vec3(1.0f, 0.45f, 0.0f));
        return true;
    }

    // The shader twin carries the same numbers.
    bool testShaderTwin() {
        std::ifstream file(std::string(PROJECT_ROOT_DIR) +
            "assets/shaders/include/albedo_plausibility.glsl");
        CHECK(file.good());
        std::stringstream buffer;
        buffer << file.rdbuf();
        const std::string source = buffer.str();
        for (const char* text : { "IRIDIUM_ALBEDO_DARK_LIMIT = 0.012983",
                "IRIDIUM_ALBEDO_DARK_STRICT_LIMIT = 0.031896",
                "IRIDIUM_ALBEDO_BRIGHT_LIMIT = 0.871367",
                "IRIDIUM_METAL_REFLECTANCE_LIMIT = 0.456411",
                "IRIDIUM_METAL_F0_THRESHOLD = 0.2",
                "0.2722287168, 0.6740817658, 0.0536895174",
                "vec3(0.0, 0.1, 1.0)", "vec3(0.0, 0.25, 0.3)", "vec3(1.0, 0.0, 0.0)",
                "vec3(1.0, 0.45, 0.0)", "metallic > 0.5" }) {
            if (source.find(text) == std::string::npos) {
                std::cerr << "  shader twin lacks: " << text << '\n';
                return false;
            }
        }
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    constexpr Test tests[] = {
        { "limits", testLimits },
        { "classification", testClassification },
        { "shader twin", testShaderTwin },
    };
    bool passed = true;
    for (const Test& test : tests) {
        const bool ok = test.run();
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << test.name << '\n';
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
