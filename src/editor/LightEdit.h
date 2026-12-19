#pragma once

#include "scene/components/LightComponent.h"

#include <glm/glm.hpp>

namespace Iridium {

    // The Inspector's light edit across a selection (M9d D4: kept free of ImGui so it
    // is tested). Every persisted field is listed here once.

    [[nodiscard]] inline bool equalLightEdit(const LightComponent& lhs,
        const LightComponent& rhs) noexcept {
        return lhs.type == rhs.type &&
            glm::all(glm::equal(lhs.colorLinearRec709, rhs.colorLinearRec709)) &&
            lhs.illuminanceLux == rhs.illuminanceLux &&
            lhs.luminousIntensityCandela == rhs.luminousIntensityCandela &&
            lhs.rangeMeters == rhs.rangeMeters &&
            lhs.sourceRadiusMeters == rhs.sourceRadiusMeters &&
            lhs.innerConeDegrees == rhs.innerConeDegrees &&
            lhs.outerConeDegrees == rhs.outerConeDegrees &&
            lhs.castsShadows == rhs.castsShadows &&
            lhs.shadowQuality == rhs.shadowQuality &&
            lhs.priority == rhs.priority &&
            lhs.colorMode == rhs.colorMode &&
            lhs.colorTemperatureKelvin == rhs.colorTemperatureKelvin &&
            lhs.colorTintDuv == rhs.colorTintDuv;
    }

    // `target` with only the fields that differ between `before` and `after`
    // replaced: editing one field of the focused light changes that field on every
    // selected light and leaves their other fields alone.
    [[nodiscard]] inline LightComponent applyLightEdit(const LightComponent& before,
        const LightComponent& after, LightComponent target) noexcept {
        if (before.type != after.type) target.type = after.type;
        if (!glm::all(glm::equal(before.colorLinearRec709, after.colorLinearRec709)))
            target.colorLinearRec709 = after.colorLinearRec709;
        if (before.illuminanceLux != after.illuminanceLux)
            target.illuminanceLux = after.illuminanceLux;
        if (before.luminousIntensityCandela != after.luminousIntensityCandela)
            target.luminousIntensityCandela = after.luminousIntensityCandela;
        if (before.rangeMeters != after.rangeMeters)
            target.rangeMeters = after.rangeMeters;
        if (before.sourceRadiusMeters != after.sourceRadiusMeters)
            target.sourceRadiusMeters = after.sourceRadiusMeters;
        if (before.innerConeDegrees != after.innerConeDegrees)
            target.innerConeDegrees = after.innerConeDegrees;
        if (before.outerConeDegrees != after.outerConeDegrees)
            target.outerConeDegrees = after.outerConeDegrees;
        if (before.castsShadows != after.castsShadows)
            target.castsShadows = after.castsShadows;
        if (before.shadowQuality != after.shadowQuality)
            target.shadowQuality = after.shadowQuality;
        if (before.priority != after.priority) target.priority = after.priority;
        if (before.colorMode != after.colorMode) target.colorMode = after.colorMode;
        if (before.colorTemperatureKelvin != after.colorTemperatureKelvin)
            target.colorTemperatureKelvin = after.colorTemperatureKelvin;
        if (before.colorTintDuv != after.colorTintDuv)
            target.colorTintDuv = after.colorTintDuv;
        return target;
    }

} // namespace Iridium
