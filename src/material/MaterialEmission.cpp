#include "material/MaterialEmission.h"

#include "renderer/color/SceneColor.h"

#include <algorithm>
#include <cmath>

namespace Iridium {

    bool validMaterialEmission(const MaterialEmissionSettings& settings) noexcept {
        return static_cast<uint8_t>(settings.mode) <=
                static_cast<uint8_t>(MaterialEmissionMode::TemperaturePhysical) &&
            std::isfinite(settings.temperatureKelvin) &&
            settings.temperatureKelvin >= MinimumEmissionTemperatureKelvin &&
            settings.temperatureKelvin <= MaximumEmissionTemperatureKelvin &&
            std::isfinite(settings.emissivity) && settings.emissivity >= 0.0f &&
            settings.emissivity <= 1.0f;
    }

    float acesCgLuminance(glm::vec3 acesCg) noexcept {
        return static_cast<float>(Color::acesCgLuminance({ acesCg.r, acesCg.g, acesCg.b }));
    }

    ResolvedTemperatureEmission resolveTemperatureEmission(
        const MaterialEmissionSettings& settings, glm::vec3 authoredFactor,
        float authoredStrength, Color::StandardObserver observer) noexcept {
        ResolvedTemperatureEmission result;
        const double kelvin = std::clamp(static_cast<double>(settings.temperatureKelvin),
            static_cast<double>(MinimumEmissionTemperatureKelvin),
            static_cast<double>(MaximumEmissionTemperatureKelvin));
        const Color::Vec3 color = Color::blackbodyAcesCg(kelvin, observer);
        result.colorAcesCg = { static_cast<float>(color[0]), static_cast<float>(color[1]),
            static_cast<float>(color[2]) };
        if (settings.mode == MaterialEmissionMode::TemperaturePhysical) {
            const double nits = Color::blackbodyLuminanceNits(kelvin) *
                std::clamp(static_cast<double>(settings.emissivity), 0.0, 1.0);
            const double scene = nits * static_cast<double>(EmissionNitsToScene);
            result.requestedNits = static_cast<float>(nits);
            result.limited = scene > static_cast<double>(MaximumSceneEmissionLuminance);
            result.strength = static_cast<float>((std::min)(scene,
                static_cast<double>(MaximumSceneEmissionLuminance)));
        }
        else {
            // The brightness the material was authored with: only the hue changes.
            const Color::Rgb authored = Color::linearSrgbToAcesCg(
                { authoredFactor.r, authoredFactor.g, authoredFactor.b });
            result.strength = static_cast<float>((std::max)(0.0,
                Color::acesCgLuminance({ authored.r, authored.g, authored.b })) *
                static_cast<double>((std::max)(authoredStrength, 0.0f)));
        }
        return result;
    }

} // namespace Iridium
