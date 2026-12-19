// M9d D4: the Inspector's light edit across a selection (editor/LightEdit.h).
#include "editor/LightEdit.h"

#include <iostream>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    bool editsOnlyTheChangedFields() {
        LightComponent focused;
        focused.type = LightType::Point;
        focused.colorLinearRec709 = { 1.0f, 0.5f, 0.25f };
        focused.luminousIntensityCandela = 800.0f;

        LightComponent other;
        other.type = LightType::Spot;
        other.colorLinearRec709 = { 0.2f, 0.4f, 0.8f };
        other.luminousIntensityCandela = 5'000.0f;
        other.colorTemperatureKelvin = 4'000.0f;
        other.colorTintDuv = 0.002f;

        // Nothing edited: nothing changes.
        CHECK(Iridium::equalLightEdit(
            Iridium::applyLightEdit(focused, focused, other), other));

        // Switching the focused light to temperature switches the other too, and
        // keeps the other's own temperature, tint, RGB colour, type and intensity.
        LightComponent after = focused;
        after.colorMode = LightColorMode::Temperature;
        LightComponent merged = Iridium::applyLightEdit(focused, after, other);
        CHECK(merged.colorMode == LightColorMode::Temperature);
        CHECK(merged.colorTemperatureKelvin == 4'000.0f);
        CHECK(merged.colorTintDuv == 0.002f);
        CHECK(merged.colorLinearRec709 == other.colorLinearRec709);
        CHECK(merged.type == LightType::Spot);
        CHECK(merged.luminousIntensityCandela == 5'000.0f);
        CHECK(!Iridium::equalLightEdit(merged, other));

        // Editing the temperature or the tint carries exactly that field.
        after = focused;
        after.colorTemperatureKelvin = 2'700.0f;
        merged = Iridium::applyLightEdit(focused, after, other);
        CHECK(merged.colorTemperatureKelvin == 2'700.0f);
        CHECK(merged.colorTintDuv == 0.002f && merged.colorMode == LightColorMode::Rgb);
        after = focused;
        after.colorTintDuv = -0.006f;
        merged = Iridium::applyLightEdit(focused, after, other);
        CHECK(merged.colorTintDuv == -0.006f);
        CHECK(merged.colorTemperatureKelvin == 4'000.0f);

        // A preset sets temperature and tint together.
        after = focused;
        after.colorTemperatureKelvin = 6'504.0f;
        after.colorTintDuv = 0.0032f;
        merged = Iridium::applyLightEdit(focused, after, other);
        CHECK(merged.colorTemperatureKelvin == 6'504.0f && merged.colorTintDuv == 0.0032f);

        // Every colour field takes part in the comparison (undo needs it).
        LightComponent changed = other;
        changed.colorTintDuv = 0.003f;
        CHECK(!Iridium::equalLightEdit(changed, other));
        changed = other;
        changed.colorTemperatureKelvin = 4'001.0f;
        CHECK(!Iridium::equalLightEdit(changed, other));
        changed = other;
        changed.colorMode = LightColorMode::Temperature;
        CHECK(!Iridium::equalLightEdit(changed, other));
        return true;
    }

} // namespace

int main() {
    if (!editsOnlyTheChangedFields()) { std::cerr << "[FAIL] light edit\n"; return 1; }
    std::cout << "[PASS] light edit\n";
    return 0;
}
