// Scene-referred grading (M9c C5a): identity, white balance (Planckian locus, CAT02),
// contrast about mid grey, ASC CDL and lift / gamma / gain in ACEScct, sanitising.

#include "renderer/color/ColorGrade.h"
#include "renderer/color/ColorLooks.h"
#include "renderer/color/ColorScience.h"
#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>

namespace {

    using namespace Iridium::Color;

    int g_failures = 0;

    void check(bool condition, const std::string& what) {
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


    // ---- M9c C5d: the perceptual set ------------------------------------------

    glm::vec3 acesFromLinearSrgb(glm::vec3 srgb) {
        static const Mat3 m = multiply(inverse(rgbToXyzMatrix(Primaries::Ap1)),
            multiply(chromaticAdaptationMatrix(Whites::D65, Whites::AcesD60,
                AdaptationMethod::Bradford), rgbToXyzMatrix(Primaries::Rec709)));
        const Vec3 v = multiply(m, Vec3{ srgb.x, srgb.y, srgb.z });
        return { static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]) };
    }

    float relativeDifference(glm::vec3 a, glm::vec3 b) {
        float worst = 0.0f;
        for (int i = 0; i < 3; ++i)
            worst = std::max(worst, std::fabs(a[i] - b[i]) / std::max(std::fabs(b[i]), 1e-6f));
        return worst;
    }

    void perceptual() {
        // The band centres are the OKLab hues of the Rec.709 primaries and secondaries.
        const glm::vec3 corners[6] = { { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 }, { 0, 1, 1 },
            { 0, 0, 1 }, { 1, 0, 1 } };
        const float centres[6] = { 29.2f, 109.8f, 142.5f, 194.8f, 264.1f, 328.4f };
        float worstHue = 0.0f;
        for (int i = 0; i < 6; ++i) {
            const Vec3 lab = linearSrgbToOklab(Vec3{ corners[i].x, corners[i].y, corners[i].z });
            float hue = static_cast<float>(std::atan2(lab[2], lab[1]) * 180.0 / 3.14159265358979);
            if (hue < 0.0f) hue += 360.0f;
            worstHue = std::max(worstHue, std::fabs(hue - centres[i]));
        }
        check(worstHue < 0.1f, "hue-band centres are the Rec.709 OKLab hues");

        // Neutrals stay neutral under saturation, vibrance and every hue band.
        ColorGrade g;
        g.perceptualSaturation = 1.6f;
        g.vibrance = 0.7f;
        for (auto& band : g.hueBands) band = { 25.0f, 2.0f, 1.5f };
        const ColorGradeFunction f(g);
        float worstGrey = 0.0f;
        for (float v = 0.001f; v < 1000.0f; v *= 3.0f) {
            const glm::vec3 grey(v);
            worstGrey = std::max(worstGrey, relativeDifference(f.apply(grey), grey));
        }
        check(worstGrey < 2e-4f, "perceptual set leaves the neutral axis alone");

        // Exposure-equivariant (no zone tints): grade(k x) = k grade(x).
        float worstScale = 0.0f;
        const glm::vec3 samples[3] = { { 0.3f, 0.1f, 0.05f }, { 0.02f, 0.2f, 0.4f },
            { 0.5f, 0.45f, 0.4f } };
        for (const glm::vec3& c : samples)
            for (float k = 0.01f; k < 200.0f; k *= 7.0f)
                worstScale = std::max(worstScale, relativeDifference(f.apply(c * k), f.apply(c) * k));
        check(worstScale < 1e-3f, "perceptual set is exposure-equivariant");

        // Monochrome keeps lightness and removes colour.
        ColorGrade mono;
        mono.perceptualSaturation = 0.0f;
        const glm::vec3 m = ColorGradeFunction(mono).apply(acesFromLinearSrgb({ 0.6f, 0.2f, 0.05f }));
        check(std::fabs(m.x - m.y) < 1e-4f * m.y && std::fabs(m.z - m.y) < 1e-4f * m.y,
            "perceptual saturation 0 gives a neutral");
        const Vec3 before = linearSrgbToOklab(Vec3{ 0.6, 0.2, 0.05 });
        // m is ACES; its OKLab lightness equals the input's.
        const Vec3 after = xyzD65ToOklab(multiply(chromaticAdaptationMatrix(Whites::AcesD60,
            Whites::D65, AdaptationMethod::Bradford), multiply(rgbToXyzMatrix(Primaries::Ap1),
                Vec3{ m.x, m.y, m.z })));
        check(std::fabs(after[0] - before[0]) < 5e-4, "monochrome keeps OKLab lightness");

        // A band touches its own hue only: red saturation 0 leaves blue alone.
        ColorGrade red;
        red.hueBands[0].saturation = 0.0f;
        const ColorGradeFunction rf(red);
        const glm::vec3 blue = acesFromLinearSrgb({ 0.02f, 0.05f, 0.6f });
        check(relativeDifference(rf.apply(blue), blue) < 1e-4f, "red band leaves blue alone");
        const glm::vec3 redOut = rf.apply(acesFromLinearSrgb({ 0.6f, 0.03f, 0.02f }));
        const glm::vec3 redIn = acesFromLinearSrgb({ 0.6f, 0.03f, 0.02f });
        check(std::fabs(redOut.x - redOut.y) < 0.5f * std::fabs(redIn.x - redIn.y),
            "red band desaturates red");

        // Vibrance lifts muted colour more than vivid colour.
        ColorGrade vib;
        vib.vibrance = 0.8f;
        const auto chromaGain = [&](glm::vec3 srgb) {
            const glm::vec3 in = acesFromLinearSrgb(srgb);
            const glm::vec3 out = ColorGradeFunction(vib).apply(in);
            const auto chroma = [](glm::vec3 a) {
                const Vec3 lab = xyzD65ToOklab(multiply(chromaticAdaptationMatrix(
                    Whites::AcesD60, Whites::D65, AdaptationMethod::Bradford),
                    multiply(rgbToXyzMatrix(Primaries::Ap1), Vec3{ a.x, a.y, a.z })));
                return std::hypot(lab[1], lab[2]);
            };
            return chroma(out) / chroma(in);
        };
        check(chromaGain({ 0.22f, 0.2f, 0.18f }) > chromaGain({ 0.6f, 0.05f, 0.02f }) + 0.3,
            "vibrance favours muted colours");

        // Shadow tints reach shadows, not highlights.
        ColorGrade tint;
        tint.shadowTint = { 264.0f, 0.5f };
        const ColorGradeFunction tf(tint);
        const glm::vec3 dark = tf.apply(glm::vec3(0.005f));
        const glm::vec3 bright = tf.apply(glm::vec3(4.0f));
        check(dark.z > dark.x * 1.05f, "shadow tint colours the shadows");
        check(relativeDifference(bright, glm::vec3(4.0f)) < 1e-4f,
            "shadow tint leaves highlights alone");

        // The packed parameters (the shader's input) carry the perceptual set.
        ColorGrade both = g;
        both.contrast = 1.2f;
        both.highlightTint = { 60.0f, 0.3f };
        const ColorGradeFunction bf(both);
        const GradeShaderParameters p = bf.shaderParameters();
        check(p.texels[9].z == 1.0f && p.texels[9].w == 1.0f, "both sets flagged");
        check(relativeDifference(applyGradeShaderParameters(p, glm::vec3(0.3f, 0.1f, 0.05f)),
            bf.apply(glm::vec3(0.3f, 0.1f, 0.05f))) < 1e-6f, "packed perceptual set");
        const GradeShaderParameters q = ColorGradeFunction(ColorGrade{}).shaderParameters();
        check(q.texels[9].z == 0.0f && q.texels[9].w == 0.0f, "identity: neither set active");
        ColorGrade only;
        only.vibrance = 0.2f;
        const GradeShaderParameters r = ColorGradeFunction(only).shaderParameters();
        check(r.texels[9].z == 1.0f && r.texels[9].w == 0.0f,
            "perceptual-only grade skips the interchange set");
    }

    void looks() {
        const auto all = builtInLooks();
        check(all.size() >= 2 && all[0].grade.isIdentity(), "first look is None");
        for (const ColorLook& look : all) {
            check(sanitised(look.grade) == look.grade,
                std::string("look within ranges: ") + std::string(look.name));
            const glm::vec3 grey = ColorGradeFunction(look.grade).apply(glm::vec3(0.18f));
            check(std::isfinite(grey.x) && std::isfinite(grey.y) && std::isfinite(grey.z),
                std::string("look finite: ") + std::string(look.name));
        }
    }

} // namespace

int main() {
    identity();
    planckian();
    whiteBalance();
    contrastAndCdl();
    sanitising();
    shaderParameters();
    perceptual();
    looks();
    std::cout << (g_failures == 0 ? "[PASS]" : "[FAIL]") << " colour grading ("
        << g_failures << " failures)\n";
    return g_failures == 0 ? 0 : 1;
}
