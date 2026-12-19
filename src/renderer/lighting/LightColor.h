#pragma once

#include "renderer/color/Spectral.h"
#include "scene/components/LightComponent.h"

#include <glm/glm.hpp>

namespace Iridium {

    // The colour a light shades with, in scene-linear ACEScg. The light's lux or
    // candela value multiplies it. Zero when the light has no usable colour.
    //
    //   RGB          the persisted linear Rec.709 colour, converted and normalised
    //                as ADR-0007 has it (scene/lighting/LightPhotometry.h).
    //   Temperature  a blackbody at the light's temperature with its Duv tint, from
    //                Planck's law under `observer`, at luminance 1. It never passes
    //                through Rec.709, so warm colours outside that gamut survive.
    [[nodiscard]] glm::vec3 lightColorAcesCg(const LightComponent& light,
        Color::StandardObserver observer) noexcept;

    // True when the light's colour depends on the observer.
    [[nodiscard]] constexpr bool lightColorUsesObserver(
        const LightComponent& light) noexcept {
        return light.colorMode == LightColorMode::Temperature;
    }

} // namespace Iridium
