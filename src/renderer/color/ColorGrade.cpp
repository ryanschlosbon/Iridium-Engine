#include "renderer/color/ColorGrade.h"

#include "renderer/color/ColorScience.h"

#include <algorithm>
#include <cmath>

namespace Iridium::Color {

    namespace {

        constexpr double ReferenceKelvin = 6504.0;
        constexpr double DuvPerTint = 0.02;

        [[nodiscard]] float finiteOr(float value, float fallback, float lo, float hi) noexcept {
            return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
        }

        [[nodiscard]] glm::vec3 finiteOr(glm::vec3 value, float fallback, float lo,
            float hi) noexcept {
            return { finiteOr(value.x, fallback, lo, hi), finiteOr(value.y, fallback, lo, hi),
                finiteOr(value.z, fallback, lo, hi) };
        }

    } // namespace

    bool ColorGrade::isIdentity() const noexcept {
        return *this == ColorGrade{};
    }

    ColorGrade sanitised(const ColorGrade& g) noexcept {
        ColorGrade s;
        s.temperatureKelvin = finiteOr(g.temperatureKelvin, 6504.0f, 1500.0f, 20000.0f);
        s.tint = finiteOr(g.tint, 0.0f, -1.0f, 1.0f);
        s.contrast = finiteOr(g.contrast, 1.0f, 0.0f, 4.0f);
        s.slope = finiteOr(g.slope, 1.0f, 0.0f, 8.0f);
        s.offset = finiteOr(g.offset, 0.0f, -1.0f, 1.0f);
        s.power = finiteOr(g.power, 1.0f, 0.1f, 8.0f);
        s.saturation = finiteOr(g.saturation, 1.0f, 0.0f, 4.0f);
        s.lift = finiteOr(g.lift, 0.0f, -1.0f, 1.0f);
        s.gamma = finiteOr(g.gamma, 1.0f, 0.1f, 8.0f);
        s.gain = finiteOr(g.gain, 1.0f, 0.0f, 8.0f);
        return s;
    }

    glm::dvec2 planckianXy(double kelvin, double duv) noexcept {
        const double t = std::clamp(kelvin, 1000.0, 25000.0);
        const auto uvAt = [](double k) {
            const double u = (0.860117757 + 1.54118254e-4 * k + 1.28641212e-7 * k * k) /
                (1.0 + 8.42420235e-4 * k + 7.08145163e-7 * k * k);
            const double v = (0.317398726 + 4.22806245e-5 * k + 4.20481691e-8 * k * k) /
                (1.0 - 2.89741816e-5 * k + 1.61456053e-7 * k * k);
            return glm::dvec2(u, v);
        };
        glm::dvec2 uv = uvAt(t);
        if (duv != 0.0) {
            // Normal to the locus (pointing above it: toward green), from its tangent.
            const glm::dvec2 tangent = glm::normalize(uvAt(t + 1.0) - uvAt(t - 1.0));
            // The tangent points toward hotter colours (u and v fall); its clockwise
            // normal points up in v, above the locus.
            uv += duv * glm::dvec2(tangent.y, -tangent.x);
        }
        const double denominator = 2.0 * uv.x - 8.0 * uv.y + 4.0;
        return { 3.0 * uv.x / denominator, 2.0 * uv.y / denominator };
    }

    struct ColorGradeFunction::State {
        ColorGrade grade;
        bool identity = true;
        bool whiteBalance = false;
        glm::mat3 whiteBalanceMatrix{ 1.0f };   // ACEScg -> ACEScg
        glm::vec3 lumaWeights{ 0.2126f, 0.7152f, 0.0722f };
    };

    ColorGradeFunction::ColorGradeFunction(const ColorGrade& grade) {
        auto s = std::make_shared<State>();
        s->grade = sanitised(grade);
        s->identity = s->grade.isIdentity();
        s->whiteBalance = s->grade.temperatureKelvin != 6504.0f || s->grade.tint != 0.0f;
        if (s->whiteBalance) {
            // The light's white (with the image-side tint convention: +tint = magenta
            // image, so the light is greener) adapted to the reference white.
            const glm::dvec2 source = planckianXy(s->grade.temperatureKelvin,
                DuvPerTint * s->grade.tint);
            const glm::dvec2 reference = planckianXy(ReferenceKelvin, 0.0);
            const Mat3 cat = chromaticAdaptationMatrix(Xy{ source.x, source.y },
                Xy{ reference.x, reference.y }, AdaptationMethod::Cat02);
            const Mat3 toXyz = rgbToXyzMatrix(Primaries::Ap1);
            const Mat3 m = multiply(inverse(toXyz), multiply(cat, toXyz));
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    s->whiteBalanceMatrix[c][r] = static_cast<float>(m.rows[r][c]);
        }
        m_state = std::move(s);
    }

    glm::vec3 ColorGradeFunction::apply(glm::vec3 acesCg) const noexcept {
        const State& s = *m_state;
        if (s.identity) return acesCg;
        const ColorGrade& g = s.grade;
        glm::vec3 linear = glm::max(acesCg, glm::vec3(0.0f));
        if (s.whiteBalance) linear = glm::max(s.whiteBalanceMatrix * linear, glm::vec3(0.0f));
        glm::vec3 x;
        for (int i = 0; i < 3; ++i) x[i] = static_cast<float>(encodeAcesCct(linear[i]));
        // Contrast about mid grey.
        static const float midGrey = static_cast<float>(encodeAcesCct(0.18));
        x = (x - midGrey) * g.contrast + midGrey;
        // ASC CDL.
        x = x * g.slope + g.offset;
        for (int i = 0; i < 3; ++i) x[i] = std::pow(std::max(x[i], 0.0f), g.power[i]);
        const float luma = glm::dot(x, s.lumaWeights);
        x = glm::vec3(luma) + (x - glm::vec3(luma)) * g.saturation;
        // Lift / gamma / gain.
        x = g.gain * (x + g.lift * (glm::vec3(1.0f) - x));
        for (int i = 0; i < 3; ++i)
            x[i] = std::pow(std::max(x[i], 0.0f), 1.0f / g.gamma[i]);
        glm::vec3 out;
        for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(decodeAcesCct(x[i]));
        return glm::max(out, glm::vec3(0.0f));
    }

    GradeShaderParameters ColorGradeFunction::shaderParameters() const noexcept {
        const State& s = *m_state;
        const ColorGrade& g = s.grade;
        GradeShaderParameters p;
        const glm::mat3& m = s.whiteBalanceMatrix;
        for (int r = 0; r < 3; ++r) p.texels[r] = glm::vec4(m[0][r], m[1][r], m[2][r], 0.0f);
        p.texels[0].w = g.contrast;
        p.texels[1].w = g.saturation;
        p.texels[2].w = s.whiteBalance ? 1.0f : 0.0f;
        p.texels[3] = glm::vec4(g.slope, 0.0f);
        p.texels[4] = glm::vec4(g.offset, 0.0f);
        p.texels[5] = glm::vec4(g.power, 0.0f);
        p.texels[6] = glm::vec4(g.lift, 0.0f);
        p.texels[7] = glm::vec4(g.gamma, 0.0f);
        p.texels[8] = glm::vec4(g.gain, 0.0f);
        return p;
    }

    glm::vec3 applyGradeShaderParameters(const GradeShaderParameters& p,
        glm::vec3 acesCg) noexcept {
        glm::vec3 linear = glm::max(acesCg, glm::vec3(0.0f));
        if (p.texels[2].w > 0.5f) {
            linear = glm::max(glm::vec3(glm::dot(glm::vec3(p.texels[0]), linear),
                glm::dot(glm::vec3(p.texels[1]), linear),
                glm::dot(glm::vec3(p.texels[2]), linear)), glm::vec3(0.0f));
        }
        glm::vec3 x;
        for (int i = 0; i < 3; ++i) x[i] = static_cast<float>(encodeAcesCct(linear[i]));
        static const float midGrey = static_cast<float>(encodeAcesCct(0.18));
        x = (x - midGrey) * p.texels[0].w + midGrey;
        x = x * glm::vec3(p.texels[3]) + glm::vec3(p.texels[4]);
        for (int i = 0; i < 3; ++i) x[i] = std::pow(std::max(x[i], 0.0f), p.texels[5][i]);
        const float luma = glm::dot(x, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        x = glm::vec3(luma) + (x - glm::vec3(luma)) * p.texels[1].w;
        x = glm::vec3(p.texels[8]) * (x + glm::vec3(p.texels[6]) * (glm::vec3(1.0f) - x));
        for (int i = 0; i < 3; ++i)
            x[i] = std::pow(std::max(x[i], 0.0f), 1.0f / p.texels[7][i]);
        glm::vec3 out;
        for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(decodeAcesCct(x[i]));
        return glm::max(out, glm::vec3(0.0f));
    }

    const ColorGrade& ColorGradeFunction::grade() const noexcept {
        return m_state->grade;
    }

    bool ColorGradeFunction::isIdentity() const noexcept {
        return m_state->identity;
    }

} // namespace Iridium::Color
