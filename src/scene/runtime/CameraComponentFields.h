#pragma once

#include "scene/runtime/ComponentFieldTable.h"

#include <span>

namespace Iridium {

    struct CameraComponent;

    // The camera's field table (schema v1, M9c C1): registry, source codec, cooked
    // encoding and editor descriptors all come from it.
    [[nodiscard]] std::span<const ComponentField> cameraComponentFields();

    // Field ranges plus far > near.
    [[nodiscard]] bool cameraComponentValid(const CameraComponent& camera);

} // namespace Iridium
