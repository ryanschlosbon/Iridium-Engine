#include "renderer/color/ColorLooks.h"

#include <array>

namespace Iridium::Color {

    namespace {

        // Hues are OKLab degrees: red ~29, orange ~60, yellow ~110, green ~142,
        // teal ~205, blue ~264, magenta ~328.
        ColorGrade filmicContrast() {
            ColorGrade g;
            g.contrast = 1.18f;
            g.perceptualSaturation = 1.06f;
            g.vibrance = 0.10f;
            return g;
        }

        ColorGrade vivid() {
            ColorGrade g;
            g.contrast = 1.08f;
            g.perceptualSaturation = 1.12f;
            g.vibrance = 0.30f;
            return g;
        }

        ColorGrade soft() {
            ColorGrade g;
            g.contrast = 0.85f;
            g.perceptualSaturation = 0.92f;
            g.lift = glm::vec3(0.012f);
            return g;
        }

        ColorGrade goldenHour() {
            ColorGrade g;
            g.temperatureKelvin = 7200.0f;
            g.contrast = 1.05f;
            g.highlightTint = { 62.0f, 0.18f };
            g.shadowTint = { 30.0f, 0.06f };
            return g;
        }

        ColorGrade overcast() {
            ColorGrade g;
            g.temperatureKelvin = 5700.0f;
            g.contrast = 0.95f;
            g.perceptualSaturation = 0.90f;
            g.shadowTint = { 250.0f, 0.10f };
            return g;
        }

        ColorGrade tealAndOrange() {
            ColorGrade g;
            g.contrast = 1.10f;
            g.vibrance = 0.10f;
            g.shadowTint = { 210.0f, 0.22f };
            g.highlightTint = { 58.0f, 0.16f };
            g.hueBands[3].hueShiftDegrees = 8.0f;    // cyan toward teal-blue
            g.hueBands[2].saturation = 0.80f;        // quieter greens
            return g;
        }

        ColorGrade bleachBypass() {
            ColorGrade g;
            g.contrast = 1.30f;
            g.perceptualSaturation = 0.50f;
            return g;
        }

        ColorGrade monochrome() {
            ColorGrade g;
            g.contrast = 1.10f;
            g.perceptualSaturation = 0.0f;
            return g;
        }

        const std::array<ColorLook, 9> Looks{ {
            { "None", "The identity grade.", ColorGrade{} },
            { "Filmic contrast", "More contrast about mid grey and a touch of colour: the\n"
                "tone-mapped feel of ACES 2 over Iridium Neutral or AgX.", filmicContrast() },
            { "Vivid", "Rich colour that lifts muted tones most (vibrance).", vivid() },
            { "Soft", "Lower contrast, gently raised blacks, quieter colour.", soft() },
            { "Golden hour", "Warm white balance with amber highlights.", goldenHour() },
            { "Overcast", "Cool, soft and slightly desaturated, with blue shadows.", overcast() },
            { "Teal and orange", "Teal shadows and warm highlights; quieter greens.",
                tealAndOrange() },
            { "Bleach bypass", "High contrast, half the colour.", bleachBypass() },
            { "Monochrome", "Black and white (perceptual: lightness is kept).", monochrome() },
        } };

    } // namespace

    std::span<const ColorLook> builtInLooks() noexcept { return Looks; }

} // namespace Iridium::Color
