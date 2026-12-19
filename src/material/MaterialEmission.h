#pragma once

#include "renderer/color/Spectral.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string_view>

namespace Iridium {

    // M9d D4: emission whose colour comes from a temperature. An Iridium override
    // stored with a material's edits; the imported material is untouched. Off is the
    // default, and a material that leaves it off is unchanged in every way.
    //
    //   Authored             the imported emissive colour and strength.
    //   TemperatureColor     the authored brightness, with the hue of a blackbody at
    //                        the temperature (lamps, screens, signs).
    //   TemperaturePhysical  the luminance Planck's law gives a body at that
    //                        temperature, times an emissivity, in the same photometric
    //                        scale as lights (glowing metal, filaments, lava).
    //
    // In both temperature modes the emissive texture is a mask: its luminance scales
    // the emission and its hue is ignored.
    enum class MaterialEmissionMode : uint8_t {
        Authored = 0,
        TemperatureColor = 1,
        TemperaturePhysical = 2,
    };

    // The glTF-style extension the edits are stored under.
    inline constexpr std::string_view MaterialEmissionExtensionName =
        "IRIDIUM_materials_emission_temperature";

    inline constexpr float MinimumEmissionTemperatureKelvin = 1'000.0f;
    inline constexpr float MaximumEmissionTemperatureKelvin = 40'000.0f;
    // Scene-linear units per nit: the scale lights use (the shader's
    // IRIDIUM_PHOTOMETRIC_TO_SCENE_SCALE; a test holds the two together).
    inline constexpr float EmissionNitsToScene = 1.0e-4f;
    // The scene target is 16-bit float. Physical emission is limited to this
    // luminance in scene units (200 million nits) so no channel can overflow it.
    inline constexpr float MaximumSceneEmissionLuminance = 20'000.0f;

    struct MaterialEmissionSettings {
        MaterialEmissionMode mode = MaterialEmissionMode::Authored;
        float temperatureKelvin = 6'500.0f;
        float emissivity = 1.0f;

        [[nodiscard]] constexpr bool isDefault() const noexcept {
            return mode == MaterialEmissionMode::Authored;
        }
        friend constexpr bool operator==(const MaterialEmissionSettings&,
            const MaterialEmissionSettings&) noexcept = default;
    };

    [[nodiscard]] bool validMaterialEmission(const MaterialEmissionSettings& settings) noexcept;

    struct ResolvedTemperatureEmission {
        // The blackbody colour in ACEScg at luminance 1.
        glm::vec3 colorAcesCg{ 1.0f };
        // What multiplies it, in scene-linear units.
        float strength = 0.0f;
        // Physical mode only: the luminance was limited to the scene target's range.
        bool limited = false;
        // Physical mode only: the luminance asked for, in nits.
        float requestedNits = 0.0f;
    };

    // `authoredFactor` is the material's linear Rec.709 emissive factor and
    // `authoredStrength` its strength. Only call for a temperature mode.
    [[nodiscard]] ResolvedTemperatureEmission resolveTemperatureEmission(
        const MaterialEmissionSettings& settings, glm::vec3 authoredFactor,
        float authoredStrength, Color::StandardObserver observer) noexcept;

    // The luminance of a scene-linear ACEScg colour.
    [[nodiscard]] float acesCgLuminance(glm::vec3 acesCg) noexcept;

} // namespace Iridium
