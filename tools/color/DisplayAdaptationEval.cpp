// IridiumDisplayAdaptationEval (M9d D2, owner gate 1): what the black-level lift and
// the surround setting do to the image, in numbers, for both production operators
// at SDR (100 nits), True Black 400 (460 nits) and Peak 1000.
//
//   IridiumDisplayAdaptationEval [--out FILE.md]
//
// Writes a Markdown report (stdout, or FILE). It evaluates the CPU operators, the
// same code the output table is baked from; no GPU and no files are read.
//   - Tone: the luminance shown for a grey ramp, per room setting and method.
//   - Colour: hue change and colourfulness ratio over a colour set, and whether any
//     result leaves the display's range.
//   - Black level: the lift for a few black levels.

#include "renderer/color/Aces2.h"
#include "renderer/color/OutputOperator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

    using namespace Iridium::Color;

    struct Condition {
        const char* name;
        float peakNits;
        ColourPrimaries limiting;
        ColourPrimaries encoding;
    };
    const Condition Conditions[] = {
        { "SDR 100 nits", 100.0f, Aces2Gamut::Rec709, Aces2Gamut::Rec709 },
        { "True Black 400 (460 nits)", 460.0f, Aces2Gamut::P3D65, Aces2Gamut::Rec2020 },
        { "Peak 1000", 1000.0f, Aces2Gamut::P3D65, Aces2Gamut::Rec2020 },
    };

    struct Room {
        const char* name;
        Surround surround;
        SurroundModel model;
    };
    const Room Rooms[] = {
        { "Dim (reference)", Surround::Dim, SurroundModel::AppearanceModel },
        { "Dark, appearance model", Surround::Dark, SurroundModel::AppearanceModel },
        { "Dark, BT.2390", Surround::Dark, SurroundModel::Bt2390 },
        { "Bright, appearance model", Surround::Bright, SurroundModel::AppearanceModel },
        { "Bright, BT.2390", Surround::Bright, SurroundModel::Bt2390 },
    };

    struct Subject {
        const char* name;
        OutputOperator id;
    };
    const Subject Subjects[] = {
        { "Iridium Neutral", OutputOperator::IridiumNeutral },
        { "ACES 2", OutputOperator::Aces2 },
    };

    // Scene values of the grey ramp (ACEScg, scene-linear; 0.18 is mid grey).
    constexpr std::array<float, 6> Greys{ 0.002f, 0.02f, 0.18f, 1.0f, 4.0f, 16.0f };

    OutputOperatorParameters parameters(const Condition& condition) {
        OutputOperatorParameters p;
        p.peakNits = condition.peakNits;
        p.limitingPrimaries = condition.limiting;
        p.encodingPrimaries = condition.encoding;
        p.gamutCompressionFocus = 1.0f;   // the product default
        return p;
    }

    float nits(glm::vec3 rgb, const ColourPrimaries& primaries) {
        const glm::mat3 toXyz = aces2RgbToRgb(primaries,
            { { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, 0.0f }, { 1.0f / 3.0f, 1.0f / 3.0f } });
        return (toXyz * rgb).y * 100.0f;
    }

    // Colours at 12 hues, 2 saturations and 3 exposures, built in the model so the
    // hues are evenly spaced.
    std::vector<glm::vec3> colourSet() {
        const Aces2JMhModel model(aces2Ap1Primaries());
        std::vector<glm::vec3> colours;
        for (const float j : { 20.0f, 45.0f, 70.0f }) {
            for (const float m : { 15.0f, 35.0f }) {
                for (int hue = 0; hue < 12; ++hue) {
                    const glm::vec3 rgb = model.fromJMh({ j, m, 30.0f * static_cast<float>(hue) });
                    if (rgb.x > 0.0f && rgb.y > 0.0f && rgb.z > 0.0f) colours.push_back(rgb);
                }
            }
        }
        return colours;
    }

    struct ColourStats {
        float meanHueShift = 0.0f;
        float maxHueShift = 0.0f;
        float meanColourfulnessRatio = 0.0f;
        int outOfRange = 0;
        int count = 0;
    };

    ColourStats compare(const IOutputOperator& plain, const IOutputOperator& adapted,
        const Condition& condition, const std::vector<glm::vec3>& colours) {
        ColourStats stats;
        const glm::mat3 toLimiting = aces2RgbToRgb(condition.encoding, condition.limiting);
        const float maximum = condition.peakNits / 100.0f;
        double hueSum = 0.0;
        double ratioSum = 0.0;
        for (const glm::vec3& colour : colours) {
            const glm::vec3 a = toLimiting * plain.evaluate(colour);
            const glm::vec3 b = toLimiting * adapted.evaluate(colour);
            const glm::vec3 ja = aces2RgbToJMh(a, condition.limiting);
            const glm::vec3 jb = aces2RgbToJMh(b, condition.limiting);
            if (ja.y < 1.0f) continue;   // too close to neutral for a hue
            float hue = std::fabs(ja.z - jb.z);
            hue = std::min(hue, 360.0f - hue);
            hueSum += hue;
            stats.maxHueShift = std::max(stats.maxHueShift, hue);
            // Colourfulness relative to lightness, so a lightness change alone is 1.
            ratioSum += (jb.y / std::max(jb.x, 1.0e-3f)) / (ja.y / std::max(ja.x, 1.0e-3f));
            constexpr float tolerance = 1.0e-3f;
            if (std::min({ b.x, b.y, b.z }) < -tolerance ||
                std::max({ b.x, b.y, b.z }) > maximum * (1.0f + tolerance))
                ++stats.outOfRange;
            ++stats.count;
        }
        if (stats.count > 0) {
            stats.meanHueShift = static_cast<float>(hueSum / stats.count);
            stats.meanColourfulnessRatio = static_cast<float>(ratioSum / stats.count);
        }
        return stats;
    }

    std::string number(float value) {
        char text[32];
        if (value < 0.1f) std::snprintf(text, sizeof(text), "%.4f", value);
        else if (value < 10.0f) std::snprintf(text, sizeof(text), "%.2f", value);
        else std::snprintf(text, sizeof(text), "%.1f", value);
        return text;
    }

    void report(std::ostream& out) {
        const std::vector<glm::vec3> colours = colourSet();
        out << "# Display adaptation evaluation (M9d D2)\n\n"
            "Generated by `IridiumDisplayAdaptationEval` from the CPU operators.\n\n";

        out << "## Tone: luminance shown for a grey ramp (nits)\n\n"
            "Scene values are scene-linear; 0.18 is mid grey and 1.0 is scene white.\n\n";
        for (const Subject& subject : Subjects) {
            for (const Condition& condition : Conditions) {
                out << "### " << subject.name << ", " << condition.name << "\n\n| Room |";
                for (const float grey : Greys) out << " " << number(grey) << " |";
                out << " mid grey vs dim |\n|---|";
                for (size_t i = 0; i < Greys.size(); ++i) out << "---:|";
                out << "---:|\n";
                float dimGrey = 0.0f;
                for (const Room& room : Rooms) {
                    OutputOperatorParameters p = parameters(condition);
                    p.adaptation.surround = room.surround;
                    p.adaptation.surroundModel = room.model;
                    const auto op = makeOutputOperator(subject.id, p);
                    out << "| " << room.name << " |";
                    float midGrey = 0.0f;
                    for (const float grey : Greys) {
                        const float y = nits(op->evaluate(glm::vec3(grey)), condition.encoding);
                        if (grey == 0.18f) midGrey = y;
                        out << " " << number(y) << " |";
                    }
                    if (room.surround == Surround::Dim) dimGrey = midGrey;
                    char change[32];
                    std::snprintf(change, sizeof(change), "%+.1f%%",
                        100.0f * (midGrey / dimGrey - 1.0f));
                    out << " " << change << " |\n";
                }
                out << "\n";
            }
        }

        out << "## Colour: change against the dim reference\n\n"
            "Over " << colours.size() << " colours (12 hues, 2 saturations, 3 exposures). "
            "Hue is the ACES 2 JMh hue in the display's limiting gamut. The colourfulness "
            "ratio is colourfulness divided by lightness, relative to dim: 1.00 means only "
            "lightness changed.\n\n"
            "| Operator | Display | Room | Mean hue shift | Max hue shift | Colourfulness "
            "ratio | Out of range |\n|---|---|---|---:|---:|---:|---:|\n";
        for (const Subject& subject : Subjects) {
            for (const Condition& condition : Conditions) {
                const auto plain = makeOutputOperator(subject.id, parameters(condition));
                for (const Room& room : Rooms) {
                    if (room.surround == Surround::Dim) continue;
                    OutputOperatorParameters p = parameters(condition);
                    p.adaptation.surround = room.surround;
                    p.adaptation.surroundModel = room.model;
                    const auto adapted = makeOutputOperator(subject.id, p);
                    const ColourStats stats = compare(*plain, *adapted, condition, colours);
                    char line[256];
                    std::snprintf(line, sizeof(line),
                        "| %s | %s | %s | %.2f° | %.2f° | %.3f | %d of %d |\n", subject.name,
                        condition.name, room.name, stats.meanHueShift, stats.maxHueShift,
                        stats.meanColourfulnessRatio, stats.outOfRange, stats.count);
                    out << line;
                }
            }
        }

        out << "\n## Black level: luminance shown near black (nits)\n\n"
            "Iridium Neutral, dim room. The first row is no lift (an OLED in a dark room).\n\n";
        constexpr std::array<float, 5> Darks{ 0.0f, 0.0005f, 0.002f, 0.02f, 0.18f };
        for (const Condition& condition : Conditions) {
            out << "### " << condition.name << "\n\n| Black level |";
            for (const float dark : Darks) out << " scene " << number(dark) << " |";
            out << "\n|---|";
            for (size_t i = 0; i < Darks.size(); ++i) out << "---:|";
            out << "\n";
            for (const float minimum : { 0.0f, 0.005f, 0.05f, 0.5f }) {
                OutputOperatorParameters p = parameters(condition);
                p.adaptation.minimumNits = minimum;
                const auto op = makeOutputOperator(OutputOperator::IridiumNeutral, p);
                out << "| " << number(minimum) << " nits |";
                for (const float dark : Darks)
                    out << " " << number(nits(op->evaluate(glm::vec3(dark)), condition.encoding))
                        << " |";
                out << "\n";
            }
            out << "\n";
        }
    }

} // namespace

int main(int argc, char** argv) {
    std::string path;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--out" && i + 1 < argc) path = argv[++i];
        else {
            std::cerr << "Usage: IridiumDisplayAdaptationEval [--out FILE.md]\n";
            return option == "--help" ? 0 : 1;
        }
    }
    std::ostringstream text;
    report(text);
    if (path.empty()) {
        std::cout << text.str();
        return 0;
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        std::cerr << "Cannot write " << path << '\n';
        return 1;
    }
    file << text.str();
    return 0;
}
