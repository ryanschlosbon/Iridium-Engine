#pragma once

// Compatibility output operators (M9c C4, ADR-0018 decision 3: "SDR-only or
// per-channel operators from other tools ... may be added as compatibility options";
// never the project default). Both bake to the output LUT like the production
// operators, so they cost nothing per frame.
//
// Khronos PBR Neutral: the published reference (KhronosGroup/ToneMapping,
// PBR_Neutral/pbrNeutral.glsl, Apache-2.0), on linear Rec.709. In SDR it is that
// function exactly, so renders match glTF viewers that use it (model-viewer,
// three.js "Neutral"). For HDR the ceiling becomes peak / reference white (scene 1.0
// shows at the reference white, as in Iridium Neutral) and compression starts 0.24
// below it, the published width.
//
// AgX: Troy Sobotka's AgX in the form Blender, Filament and three.js ship (three.js
// tonemapping_pars_fragment AgXToneMapping, MIT: Rec.2020 inset and outset matrices,
// log2 window, the iolite polynomial sigmoid, 2.2 power). In SDR it is that function
// exactly. Peak-aware for HDR: the window keeps its 10 stops below mid grey, its top
// moves up so that mid grey shows at its SDR luminance x reference white / 100 and
// the sigmoid's top reaches the peak; the extra stops are highlight range.
//
// Both are per-channel (R, G and B are tone mapped separately), so hue shifts with
// exposure; the colour evaluation reports how much.

#include "renderer/color/OutputOperator.h"

#include <memory>

namespace Iridium::Color {

    class KhronosPbrNeutral final : public IOutputOperator {
    public:
        explicit KhronosPbrNeutral(const OutputOperatorParameters& parameters);

        [[nodiscard]] glm::vec3 evaluate(glm::vec3 acesCg) const noexcept override;
        [[nodiscard]] OutputOperatorTraits traits() const noexcept override;

        // The published function, linear Rec.709 in and out (1.0 = the ceiling);
        // `ceiling` 1 is the reference exactly. Exposed for tests.
        [[nodiscard]] static glm::vec3 reference(glm::vec3 linearRec709,
            float ceiling = 1.0f) noexcept;

        struct State;

    private:
        std::shared_ptr<const State> m_state;
    };

    class AgX final : public IOutputOperator {
    public:
        explicit AgX(const OutputOperatorParameters& parameters);

        [[nodiscard]] glm::vec3 evaluate(glm::vec3 acesCg) const noexcept override;
        [[nodiscard]] OutputOperatorTraits traits() const noexcept override;

        // three.js AgXToneMapping (exposure 1), linear sRGB in and out. Tests
        // compare the SDR operator with it.
        [[nodiscard]] static glm::vec3 reference(glm::vec3 linearSrgb) noexcept;
        // The log2 window's top for this display (AgX's 4.026069 in SDR).
        [[nodiscard]] float maximumEv() const noexcept;

        struct State;

    private:
        std::shared_ptr<const State> m_state;
    };

} // namespace Iridium::Color
