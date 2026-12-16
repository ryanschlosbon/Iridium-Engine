// Scene-referred grading (M9c C5a): identity, white balance (Planckian locus, CAT02),
// contrast about mid grey, ASC CDL and lift / gamma / gain in ACEScct, sanitising.

#include "renderer/color/ColorGrade.h"
#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>

namespace {

    using namespace Iridium::Color;

    int g_failures = 0;

    void check(bool condition, const char* what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++g_failures;
        }
    }

    bool near(float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; }

    void identity() {
        const ColorGradeFunction f{ ColorGrade{} };
        check(f.isIdentity(), "default grade is the identity");
        for (const glm::vec3 c : { glm::vec3(0.0f), glm::vec3(0.18f), glm::vec3(3.0f, 0.2f, 40.0f),
                 glm::vec3(-1.0f, 0.5f, 1e-6f) })
            check(f.apply(c) == c, "identity grade returns its input untouched");
    }

    void planckian() {
        const glm::dvec2 d65 = planckianXy(6504.0, 0.0);
        check(std::fabs(d65.x - 0.3135) < 0.002 && std::fabs(d65.y - 0.3236) < 0.002,
            "6504 K on the Planckian locus");
        const glm::dvec2 a = planckianXy(2856.0, 0.0);
        check(std::fabs(a.x - 0.4476) < 0.002 && std::fabs(a.y - 0.4074) < 0.002,
            "2856 K = CIE illuminant A");
        check(planckianXy(6504.0, 0.01).y > d65.y, "positive Duv moves toward green");
    }

    void whiteBalance() {
        ColorGrade warmLight;
        warmLight.temperatureKelvin = 3200.0f;   // light was warm -> image cooler
        const glm::vec3 grey = ColorGradeFunction(warmLight).apply(glm::vec3(0.18f));
        check(grey.z > grey.x, "3200 K white balance cools the image");
        // A surface lit by 3200 K light comes out neutral.
        ColorGrade coolLight;
        coolLight.temperatureKelvin = 9000.0f;
        const glm::vec3 warmer = ColorGradeFunction(coolLight).apply(glm::vec3(0.18f));
        check(warmer.x > warmer.z, "9000 K white balance warms the image");
        ColorGrade tinted;
        tinted.tint = 0.5f;
        const glm::vec3 magenta = ColorGradeFunction(tinted).apply(glm::vec3(0.18f));
        check(magenta.y < magenta.x && magenta.y < magenta.z, "+tint gives a magenta image");
    }

    void contrastAndCdl() {
        ColorGrade c;
        c.contrast = 1.5f;
        const ColorGradeFunction f(c);
        check(near(f.apply(glm::vec3(0.18f)).x, 0.18f, 1e-4f), "contrast pivots on mid grey");
        check(f.apply(glm::vec3(1.0f)).x > 1.0f && f.apply(glm::vec3(0.05f)).x < 0.05f,
            "contrast spreads around mid grey");

        ColorGrade cdl;
        cdl.slope = { 1.1f, 1.0f, 1.0f };
        cdl.offset = { 0.0f, 0.02f, 0.0f };
        cdl.power = { 1.0f, 1.0f, 1.2f };
        const glm::vec3 in(0.3f, 0.2f, 0.1f);
        const glm::vec3 out = ColorGradeFunction(cdl).apply(in);
        const auto expect = [](double v, double slope, double offset, double power) {
            const double x = std::pow(std::max(encodeAcesCct(v) * slope + offset, 0.0), power);
            return static_cast<float>(decodeAcesCct(x));
        };
        check(near(out.x, expect(0.3, 1.1, 0.0, 1.0), 1e-4f) &&
            near(out.y, expect(0.2, 1.0, 0.02, 1.0), 1e-4f) &&
            near(out.z, expect(0.1, 1.0, 0.0, 1.2), 1e-4f), "CDL = ASC formula in ACEScct");

        ColorGrade grey;
        grey.saturation = 0.0f;
        const glm::vec3 g = ColorGradeFunction(grey).apply(glm::vec3(0.4f, 0.1f, 0.05f));
        check(near(g.x, g.y, 1e-5f) && near(g.y, g.z, 1e-5f), "saturation 0 is neutral");

        ColorGrade lgg;
        lgg.gain = glm::vec3(1.2f);
        check(ColorGradeFunction(lgg).apply(glm::vec3(0.18f)).x > 0.18f, "gain brightens");
        lgg = {};
        lgg.lift = glm::vec3(0.05f);
        check(ColorGradeFunction(lgg).apply(glm::vec3(0.001f)).x > 0.001f, "lift raises shadows");
    }

    void sanitising() {
        ColorGrade bad;
        bad.contrast = std::numeric_limits<float>::quiet_NaN();
        bad.temperatureKelvin = 100.0f;
        bad.gamma = glm::vec3(0.0f);
        const ColorGrade s = sanitised(bad);
        check(s.contrast == 1.0f && s.temperatureKelvin == 1500.0f && s.gamma.x == 0.1f,
            "sanitised clamps and resets");
        const glm::vec3 out = ColorGradeFunction(bad).apply(glm::vec3(0.5f));
        check(std::isfinite(out.x) && out.x >= 0.0f, "a hostile grade stays finite");
    }

    // M9c C5b: volume grades are evaluated per pixel from packed parameters. The
    // shader's CPU twin, fed the packed parameters, equals the grade function.
    void shaderParameters() {
        ColorGrade warm;
        warm.temperatureKelvin = 5200.0f;
        warm.tint = 0.1f;
        warm.contrast = 1.2f;
        warm.slope = { 1.05f, 1.0f, 0.95f };
        warm.offset = { 0.0f, 0.0f, 0.01f };
        warm.power = { 1.0f, 1.0f, 1.1f };
        warm.saturation = 1.15f;
        warm.lift = { 0.01f, 0.0f, -0.01f };
        warm.gamma = { 1.0f, 1.05f, 1.0f };
        warm.gain = { 1.0f, 1.0f, 0.98f };
        for (const ColorGrade& grade : { warm, ColorGrade{ .contrast = 0.7f } }) {
            const ColorGradeFunction f(grade);
            const GradeShaderParameters p = f.shaderParameters();
            float worst = 0.0f;
            for (float r = 0.001f; r < 500.0f; r *= 1.9f)
                for (float g = 0.001f; g < 500.0f; g *= 2.3f)
                    for (float b = 0.001f; b < 500.0f; b *= 2.9f) {
                        const glm::vec3 c(r, g, b);
                        const glm::vec3 want = f.apply(c);
                        const glm::vec3 got = applyGradeShaderParameters(p, c);
                        for (int i = 0; i < 3; ++i)
                            worst = std::max(worst,
                                std::fabs(got[i] - want[i]) / std::max(want[i], 1e-6f));
                    }
            check(worst < 1e-5f, "packed shader parameters reproduce the grade");
        }
        const GradeShaderParameters none = ColorGradeFunction(ColorGrade{}).shaderParameters();
        check(none.texels[2].w == 0.0f && none.texels[0].w == 1.0f,
            "identity: no white balance, unit contrast");
    }

} // namespace

int main() {
    identity();
    planckian();
    whiteBalance();
    contrastAndCdl();
    sanitising();
    shaderParameters();
    std::cout << (g_failures == 0 ? "[PASS]" : "[FAIL]") << " colour grading ("
        << g_failures << " failures)\n";
    return g_failures == 0 ? 0 : 1;
}
