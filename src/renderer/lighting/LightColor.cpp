#include "renderer/lighting/LightColor.h"

#include "scene/lighting/LightPhotometry.h"

#include <algorithm>
#include <cmath>

namespace Iridium {

    glm::vec3 lightColorAcesCg(const LightComponent& light,
        Color::StandardObserver observer) noexcept {
        if (light.colorMode != LightColorMode::Temperature)
            return normalizedAp1LightChromaticity(light.colorLinearRec709);
        if (!std::isfinite(light.colorTemperatureKelvin) ||
            !std::isfinite(light.colorTintDuv)) return {};
        const double kelvin = std::clamp(
            static_cast<double>(light.colorTemperatureKelvin),
            static_cast<double>(LightComponent::MinimumColorTemperatureKelvin),
            static_cast<double>(LightComponent::MaximumColorTemperatureKelvin));
        const double duv = std::clamp(static_cast<double>(light.colorTintDuv),
            -static_cast<double>(LightComponent::MaximumColorTintDuv),
            static_cast<double>(LightComponent::MaximumColorTintDuv));
        const Color::Vec3 rgb = Color::blackbodyAcesCg(kelvin, duv, observer);
        return { static_cast<float>(rgb[0]), static_cast<float>(rgb[1]),
            static_cast<float>(rgb[2]) };
    }

} // namespace Iridium
