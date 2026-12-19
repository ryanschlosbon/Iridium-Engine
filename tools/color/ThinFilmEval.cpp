// IridiumThinFilmEval (M9d D5): the thin-film model against its spectral reference.
//
//   IridiumThinFilmEval [--out FILE.md]
//
// Writes a Markdown report (stdout, or FILE). CPU only; no GPU and no files are read.
// Over film thickness (0 to 2,000 nm), view angle, film index and base reflectance it
// compares, in ACEScg reflectance:
//   - the model the shader implements (material/ThinFilm.h),
//   - the three-cosine tint it replaces,
// with the exact Airy formula integrated at every nanometre
// (material/ThinFilmReference.h). The colour difference is also given as Delta E ITP,
// for the film lit by white at 203 nits.

#include "material/ThinFilm.h"
#include "material/ThinFilmReference.h"
#include "renderer/color/ColorScience.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

    using namespace Iridium;

    constexpr double ReferenceWhiteNits = 203.0;

    Color::Vec3 ictcp(const Color::Vec3& acesCgReflectance) {
        static const Color::Mat3 toRec2020 = Color::rgbToRgbMatrix(Color::Primaries::Ap1,
            Color::Primaries::Rec2020, Color::AdaptationMethod::Bradford);
        Color::Vec3 rgb = Color::multiply(toRec2020, acesCgReflectance);
        for (double& v : rgb) v = (std::max)(v, 0.0) * ReferenceWhiteNits;
        return Color::rec2020NitsToIctcp(rgb);
    }

    // The tint M9d D5 replaces: one cosine per channel, ignoring the base.
    glm::vec3 legacyTint(float ior, float thicknessNm, float cosTheta) {
        const glm::vec3 wavelengths{ 650.0f, 510.0f, 475.0f };
        const glm::vec3 phase = 4.0f * 3.14159265f * (std::max)(ior, 1.0f) *
            thicknessNm * cosTheta / wavelengths;
        return glm::clamp(glm::vec3(0.5f) + 0.5f * glm::cos(phase), glm::vec3(0.0f),
            glm::vec3(1.0f));
    }

    struct Score {
        double maxError = 0.0;
        double meanError = 0.0;
        double maxDeltaE = 0.0;
        double meanDeltaE = 0.0;
        size_t count = 0;
        void add(const Color::Vec3& truth, const glm::vec3& value) {
            const Color::Vec3 v{ value.r, value.g, value.b };
            double error = 0.0;
            for (size_t c = 0; c < 3; ++c) error = (std::max)(error, std::abs(v[c] - truth[c]));
            const double deltaE = Color::deltaEItp(ictcp(truth), ictcp(v));
            maxError = (std::max)(maxError, error);
            maxDeltaE = (std::max)(maxDeltaE, deltaE);
            meanError += error;
            meanDeltaE += deltaE;
            ++count;
        }
        void finish() {
            if (count == 0) return;
            meanError /= static_cast<double>(count);
            meanDeltaE /= static_cast<double>(count);
        }
    };

    constexpr std::array FilmIors{ 1.2, 1.33, 1.5, 1.8, 2.2 };
    constexpr std::array Cosines{ 1.0, 0.9, 0.7, 0.5, 0.3, 0.1 };
    constexpr std::array BaseF0s{ 0.02, 0.04, 0.1, 0.3, 0.6, 0.9, 0.98 };

    std::string row(const char* label, Score score) {
        score.finish();
        std::ostringstream out;
        out.setf(std::ios::fixed);
        out.precision(4);
        out << "| " << label << " | " << score.maxError << " | " << score.meanError;
        out.precision(2);
        out << " | " << score.maxDeltaE << " | " << score.meanDeltaE << " |\n";
        return out.str();
    }

} // namespace

int main(int argc, char** argv) {
    std::string outPath;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--out") outPath = argv[i + 1];

    std::ostringstream report;
    report << "# Thin film: the model against the spectral reference\n\n"
        "Reflectance in ACEScg. The reference is the exact Airy formula, both\n"
        "polarisations, at every nanometre under CIE D65. Thickness 0 to 2,000 nm in\n"
        "25 nm steps; film index 1.2 to 2.2; view angle from head-on to grazing; base\n"
        "reflectance 0.02 to 0.98. Delta E ITP is for the film lit by white at 203 nits.\n\n";

    for (const Color::StandardObserver observer : { Color::StandardObserver::Cie1931TwoDegree,
            Color::StandardObserver::Cie2015TwoDegree }) {
        Score model, legacy, dielectric, metal;
        std::array<Score, 6> byAngle{};
        for (const double ior : FilmIors) {
            for (size_t angle = 0; angle < Cosines.size(); ++angle) {
                for (const double f0 : BaseF0s) {
                    for (double thickness = 0.0; thickness <= 2000.0; thickness += 25.0) {
                        const Color::Vec3 truth = ThinFilmReference::reflectance(
                            ior, thickness, Cosines[angle], f0, observer);
                        const glm::vec3 value = thinFilmReflectance(static_cast<float>(ior),
                            static_cast<float>(thickness), static_cast<float>(Cosines[angle]),
                            glm::vec3(static_cast<float>(f0)), observer);
                        model.add(truth, value);
                        byAngle[angle].add(truth, value);
                        (f0 <= 0.1 ? dielectric : metal).add(truth, value);
                        legacy.add(truth, legacyTint(static_cast<float>(ior),
                            static_cast<float>(thickness), static_cast<float>(Cosines[angle])));
                    }
                }
            }
        }
        report << "## " << (observer == Color::StandardObserver::Cie2015TwoDegree
            ? "CIE 2015" : "CIE 1931") << " observer\n\n"
            "| Case | Largest error | Mean error | Largest Delta E ITP | Mean Delta E ITP |\n"
            "|---|---|---|---|---|\n";
        report << row("Model, all cases", model);
        report << row("Model, base reflectance up to 0.1", dielectric);
        report << row("Model, base reflectance 0.3 and above", metal);
        for (size_t angle = 0; angle < Cosines.size(); ++angle) {
            std::ostringstream label;
            label << "Model, cosine " << Cosines[angle];
            report << row(label.str().c_str(), byAngle[angle]);
        }
        // How the error falls with the number of series terms.
        for (const int orders : { 1, 2, 3, 4 }) {
            Score score;
            for (const double ior : FilmIors)
                for (const double cosine : Cosines)
                    for (const double f0 : BaseF0s)
                        for (double thickness = 0.0; thickness <= 2000.0; thickness += 25.0)
                            score.add(ThinFilmReference::reflectance(ior, thickness, cosine, f0, observer),
                                thinFilmReflectance(static_cast<float>(ior),
                                    static_cast<float>(thickness), static_cast<float>(cosine),
                                    glm::vec3(static_cast<float>(f0)), observer, orders));
            std::ostringstream label;
            label << "Model with " << orders << (orders == 1 ? " exact term" : " exact terms") << " and the closed-form rest";
            report << row(label.str().c_str(), score);
        }
        report << row("Three-cosine tint (replaced), all cases", legacy);
        report << '\n';
    }

    if (outPath.empty()) std::cout << report.str();
    else {
        std::ofstream file(outPath, std::ios::binary);
        file << report.str();
        std::cout << "wrote " << outPath << '\n';
    }
    return 0;
}
