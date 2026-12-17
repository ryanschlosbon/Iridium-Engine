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

        // OKLab hues of the Rec.709 red, yellow, green, cyan, blue and magenta: the
        // hue-band centres (output.frag HUE_BAND_CENTRES).
        constexpr std::array<float, HueBandCount> HueBandCentres{
            29.2f, 109.8f, 142.5f, 194.8f, 264.1f, 328.4f };

        // Raised-cosine partition of unity between neighbouring centres.
        void hueBandWeights(float hueDegrees, std::array<float, HueBandCount>& w) noexcept {
            w.fill(0.0f);
            float h = hueDegrees - 360.0f * std::floor(hueDegrees / 360.0f);
            if (h < HueBandCentres[0]) h += 360.0f;
            int i = HueBandCount - 1;
            for (int k = 0; k < HueBandCount - 1; ++k)
                if (h >= HueBandCentres[k] && h < HueBandCentres[k + 1]) { i = k; break; }
            const int j = (i + 1) % HueBandCount;
            const float next = j == 0 ? HueBandCentres[0] + 360.0f : HueBandCentres[j];
            const float t = (h - HueBandCentres[i]) / (next - HueBandCentres[i]);
            w[i] = 0.5f * (1.0f + std::cos(3.14159265f * t));
            w[j] = 1.0f - w[i];
        }

        [[nodiscard]] float smoothstep(float e0, float e1, float x) noexcept {
            const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        [[nodiscard]] glm::vec3 rows(const GradeShaderParameters& p, int first,
            glm::vec3 v) noexcept {
            return { glm::dot(glm::vec3(p.texels[first]), v),
                glm::dot(glm::vec3(p.texels[first + 1]), v),
                glm::dot(glm::vec3(p.texels[first + 2]), v) };
        }

        void putRows(GradeShaderParameters& p, int first, const Mat3& m) noexcept {
            for (int r = 0; r < 3; ++r)
                p.texels[first + r] = glm::vec4(static_cast<float>(m.rows[r][0]),
                    static_cast<float>(m.rows[r][1]), static_cast<float>(m.rows[r][2]), 0.0f);
        }

        // The ACEScg luminance (AP1 -> XYZ Y row): the zone tints' stops from mid grey.
        constexpr glm::vec3 Ap1Luminance{ 0.2722287f, 0.6740818f, 0.0536895f };

        // The perceptual set (C5d) on linear ACEScg, from packed parameters (shared by
        // ColorGradeFunction::apply and the shader twin; output.frag mirrors it).
        [[nodiscard]] glm::vec3 applyPerceptual(const GradeShaderParameters& p,
            glm::vec3 linear) noexcept {
            const glm::vec3 lms = rows(p, 18, linear);
            const glm::vec3 lmsRoot{ std::cbrt(lms.x), std::cbrt(lms.y), std::cbrt(lms.z) };
            const glm::vec3 lab = rows(p, 24, lmsRoot);
            float lightness = lab.x;
            if (!(lightness > 1.0e-7f)) return linear;
            float chroma = std::hypot(lab.y, lab.z);
            float hue = std::atan2(lab.z, lab.y) * (180.0f / 3.14159265f);
            const float relativeChroma = chroma / lightness;
            chroma *= p.texels[9].x;
            chroma *= 1.0f + p.texels[9].y * (1.0f - std::clamp(relativeChroma / 0.3f, 0.0f, 1.0f));
            std::array<float, HueBandCount> w{};
            hueBandWeights(hue, w);
            float shift = 0.0f, bandSaturation = 0.0f, stops = 0.0f;
            for (int b = 0; b < HueBandCount; ++b) {
                shift += w[b] * p.texels[10 + b].x;
                bandSaturation += w[b] * p.texels[10 + b].y;
                stops += w[b] * p.texels[10 + b].z;
            }
            // Bands fade out toward neutral, where hue is undefined.
            const float fade = smoothstep(0.0f, 0.05f, relativeChroma);
            hue += shift * fade;
            chroma *= 1.0f + (bandSaturation - 1.0f) * fade;
            const float scale = std::exp2(stops * fade / 3.0f);
            lightness *= scale;
            chroma *= scale;
            const float radians = hue * (3.14159265f / 180.0f);
            float a = chroma * std::cos(radians);
            float b = chroma * std::sin(radians);
            // Zone tints, in stops from mid grey of the exposed scene.
            const float zoneStops = std::log2(std::max(glm::dot(linear, Ap1Luminance), 1.0e-10f) / 0.18f);
            const float shadows = 1.0f - smoothstep(-3.0f, -0.5f, zoneStops);
            const float highlights = smoothstep(0.5f, 3.0f, zoneStops);
            const float midtones = std::max(1.0f - shadows - highlights, 0.0f);
            const auto tint = [&](float weight, float hueDegrees, float strength) {
                if (!(strength > 0.0f) || !(weight > 0.0f)) return;
                const float t = hueDegrees * (3.14159265f / 180.0f);
                a += weight * 0.1f * strength * lightness * std::cos(t);
                b += weight * 0.1f * strength * lightness * std::sin(t);
            };
            tint(shadows, p.texels[16].x, p.texels[16].y);
            tint(midtones, p.texels[16].z, p.texels[16].w);
            tint(highlights, p.texels[17].x, p.texels[17].y);
            const glm::vec3 root = rows(p, 27, glm::vec3(lightness, a, b));
            return glm::max(rows(p, 21, root * root * root), glm::vec3(0.0f));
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
        s.perceptualSaturation = finiteOr(g.perceptualSaturation, 1.0f, 0.0f, 4.0f);
        s.vibrance = finiteOr(g.vibrance, 0.0f, -1.0f, 1.0f);
        for (int b = 0; b < HueBandCount; ++b) {
            s.hueBands[b].hueShiftDegrees = finiteOr(g.hueBands[b].hueShiftDegrees, 0.0f, -60.0f, 60.0f);
            s.hueBands[b].saturation = finiteOr(g.hueBands[b].saturation, 1.0f, 0.0f, 4.0f);
            s.hueBands[b].exposureStops = finiteOr(g.hueBands[b].exposureStops, 0.0f, -4.0f, 4.0f);
        }
        const auto tint = [](const ZoneTint& t) {
            return ZoneTint{ finiteOr(t.hueDegrees, 0.0f, -360.0f, 360.0f),
                finiteOr(t.strength, 0.0f, 0.0f, 1.0f) };
        };
        s.shadowTint = tint(g.shadowTint);
        s.midtoneTint = tint(g.midtoneTint);
        s.highlightTint = tint(g.highlightTint);
        s.lut = g.lut;
        s.lutStrength = finiteOr(g.lutStrength, 1.0f, 0.0f, 1.0f);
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
        bool interchange = false;   // anything before the perceptual set
        bool perceptual = false;
        glm::mat3 whiteBalanceMatrix{ 1.0f };   // ACEScg -> ACEScg
        glm::vec3 lumaWeights{ 0.2126f, 0.7152f, 0.0722f };
        GradeShaderParameters parameters{};
        std::shared_ptr<const ColorLut> lut;
    };

    ColorGradeFunction::ColorGradeFunction(const ColorGrade& grade,
        std::shared_ptr<const ColorLut> lut) {
        auto s = std::make_shared<State>();
        s->grade = sanitised(grade);
        if (!s->grade.lut.isNil() && s->grade.lutStrength > 0.0f && lut && lut->valid())
            s->lut = std::move(lut);
        // A LUT that has not loaded yet (or at strength 0) applies nothing.
        ColorGrade effective = s->grade;
        if (!s->lut) effective.lut = {}, effective.lutStrength = 1.0f;
        s->identity = effective.isIdentity();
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
        // Packed parameters (also what the shader reads).
        const ColorGrade& g = s->grade;
        GradeShaderParameters& p = s->parameters;
        const glm::mat3& m = s->whiteBalanceMatrix;
        for (int r = 0; r < 3; ++r) p.texels[r] = glm::vec4(m[0][r], m[1][r], m[2][r], 0.0f);
        p.texels[0].w = g.contrast;
        p.texels[1].w = g.saturation;
        p.texels[2].w = s->whiteBalance ? 1.0f : 0.0f;
        p.texels[3] = glm::vec4(g.slope, 0.0f);
        p.texels[4] = glm::vec4(g.offset, 0.0f);
        p.texels[5] = glm::vec4(g.power, 0.0f);
        p.texels[6] = glm::vec4(g.lift, 0.0f);
        p.texels[7] = glm::vec4(g.gamma, 0.0f);
        p.texels[8] = glm::vec4(g.gain, 0.0f);
        ColorGrade interchangeOnly = g;
        interchangeOnly.perceptualSaturation = 1.0f;
        interchangeOnly.vibrance = 0.0f;
        interchangeOnly.hueBands = {};
        interchangeOnly.shadowTint = interchangeOnly.midtoneTint =
            interchangeOnly.highlightTint = {};
        interchangeOnly.lut = {};
        interchangeOnly.lutStrength = 1.0f;
        ColorGrade withoutLut = g;
        withoutLut.lut = {};
        withoutLut.lutStrength = 1.0f;
        s->interchange = !interchangeOnly.isIdentity();
        s->perceptual = !(interchangeOnly == withoutLut);
        p.texels[9] = glm::vec4(g.perceptualSaturation, g.vibrance, s->perceptual ? 1.0f : 0.0f,
            s->interchange ? 1.0f : 0.0f);
        for (int b = 0; b < HueBandCount; ++b)
            p.texels[10 + b] = glm::vec4(g.hueBands[b].hueShiftDegrees, g.hueBands[b].saturation,
                g.hueBands[b].exposureStops, 0.0f);
        p.texels[16] = glm::vec4(g.shadowTint.hueDegrees, g.shadowTint.strength,
            g.midtoneTint.hueDegrees, g.midtoneTint.strength);
        p.texels[17] = glm::vec4(g.highlightTint.hueDegrees, g.highlightTint.strength, 0.0f, 0.0f);
        // ACEScg -> XYZ (Bradford D60 -> D65) -> OKLab LMS, and OKLab's Lab matrix. The
        // LMS rows are normalised so ACES white maps to LMS (1, 1, 1) exactly (OKLab's
        // matrix maps D65 there only to ~1e-4), which the Lab matrix sends to zero
        // chroma: neutrals stay exactly neutral through the perceptual set.
        static const Mat3 acesToLms = [] {
            Mat3 m = multiply(oklabXyzToLmsMatrix(),
                multiply(chromaticAdaptationMatrix(Whites::AcesD60, Whites::D65,
                    AdaptationMethod::Bradford), rgbToXyzMatrix(Primaries::Ap1)));
            for (auto& row : m.rows) {
                const double sum = row[0] + row[1] + row[2];
                for (double& v : row) v /= sum;
            }
            return m;
        }();
        static const Mat3 lmsToLab = oklabLmsToLabMatrix();
        putRows(p, 18, acesToLms);
        putRows(p, 21, inverse(acesToLms));
        putRows(p, 24, lmsToLab);
        putRows(p, 27, inverse(lmsToLab));
        if (s->lut) {
            p.texels[30] = glm::vec4(s->lut->domainMin, 1.0f);
            p.texels[31] = glm::vec4(s->lut->domainMax, g.lutStrength);
        }
        m_state = std::move(s);
    }

    glm::vec3 ColorGradeFunction::apply(glm::vec3 acesCg) const noexcept {
        const State& s = *m_state;
        if (s.identity) return acesCg;
        return applyGradeShaderParameters(s.parameters, acesCg, s.lut.get());
    }

    const std::shared_ptr<const ColorLut>& ColorGradeFunction::lut() const noexcept {
        return m_state->lut;
    }

    GradeShaderParameters ColorGradeFunction::shaderParameters() const noexcept {
        return m_state->parameters;
    }

    glm::vec3 applyGradeShaderParameters(const GradeShaderParameters& p,
        glm::vec3 acesCg, const ColorLut* lut) noexcept {
        glm::vec3 linear = glm::max(acesCg, glm::vec3(0.0f));
        const bool interchange = p.texels[9].w > 0.5f;
        const bool look = p.texels[30].w > 0.5f && lut != nullptr;
        if (interchange || look) {
            if (interchange && p.texels[2].w > 0.5f) {
                linear = glm::max(glm::vec3(glm::dot(glm::vec3(p.texels[0]), linear),
                    glm::dot(glm::vec3(p.texels[1]), linear),
                    glm::dot(glm::vec3(p.texels[2]), linear)), glm::vec3(0.0f));
            }
            glm::vec3 x;
            for (int i = 0; i < 3; ++i) x[i] = static_cast<float>(encodeAcesCct(linear[i]));
            if (interchange) {
                static const float midGrey = static_cast<float>(encodeAcesCct(0.18));
                x = (x - midGrey) * p.texels[0].w + midGrey;
                x = x * glm::vec3(p.texels[3]) + glm::vec3(p.texels[4]);
                for (int i = 0; i < 3; ++i) x[i] = std::pow(std::max(x[i], 0.0f), p.texels[5][i]);
                const float luma = glm::dot(x, glm::vec3(0.2126f, 0.7152f, 0.0722f));
                x = glm::vec3(luma) + (x - glm::vec3(luma)) * p.texels[1].w;
                x = glm::vec3(p.texels[8]) * (x + glm::vec3(p.texels[6]) * (glm::vec3(1.0f) - x));
                for (int i = 0; i < 3; ++i)
                    x[i] = std::pow(std::max(x[i], 0.0f), 1.0f / p.texels[7][i]);
            }
            // The authored look LUT closes the ACEScct chain (as a Resolve node graph).
            if (look) x = x + (lut->sample(x) - x) * p.texels[31].w;
            for (int i = 0; i < 3; ++i) linear[i] = static_cast<float>(decodeAcesCct(x[i]));
            linear = glm::max(linear, glm::vec3(0.0f));
        }
        // The perceptual set last, on scene colour.
        if (p.texels[9].z > 0.5f) linear = applyPerceptual(p, linear);
        return linear;
    }

    const ColorGrade& ColorGradeFunction::grade() const noexcept {
        return m_state->grade;
    }

    bool ColorGradeFunction::isIdentity() const noexcept {
        return m_state->identity;
    }

} // namespace Iridium::Color
