#pragma once

#include "renderer/color/ColorGrade.h"

#include "scene/runtime/ComponentFieldTable.h"

#include <span>

namespace Iridium {

    struct PostProcessVolumeComponent;
    struct PostExposureComponent;
    struct PostBloomComponent;
    struct PostGradingComponent;
    struct PostLensComponent;

    // Field tables (schema v1, M9c C1c) of the post-process volume and the effect
    // components; registry, source codec, cooked encoding and editor descriptors all
    // come from them.
    [[nodiscard]] std::span<const ComponentField> postProcessVolumeFields();
    [[nodiscard]] std::span<const ComponentField> postExposureFields();
    [[nodiscard]] std::span<const ComponentField> postBloomFields();
    [[nodiscard]] std::span<const ComponentField> postGradingFields();   // M9c C5b
    [[nodiscard]] std::span<const ComponentField> postLensFields();      // M9c C9

    [[nodiscard]] bool postProcessVolumeValid(const PostProcessVolumeComponent& value);
    // Field ranges plus minimum <= maximum EV100 and low < high percentile.
    [[nodiscard]] bool postExposureValid(const PostExposureComponent& value);
    [[nodiscard]] bool postBloomValid(const PostBloomComponent& value);
    [[nodiscard]] bool postGradingValid(const PostGradingComponent& value);
    [[nodiscard]] bool postLensValid(const PostLensComponent& value);

    // M9c C5d: a grading component that overrides every group with `grade` (look
    // presets, the qualification volume grade).
    void setPostGradingFromGrade(PostGradingComponent& component,
        const Color::ColorGrade& grade) noexcept;

} // namespace Iridium
