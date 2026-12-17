#pragma once

#include "editor/EditorComponentRegistry.h"
#include "scene/runtime/ComponentFieldTable.h"
#include "core/types/AssetGuid.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <string>

namespace Iridium {

    // M9c C1: inspector properties of a field-table component, generated from the
    // same table as its registry, source and cooked encodings (display order follows
    // the table). Ranges become the editor's slider limits.
    inline void appendComponentFieldProperties(EditorComponentDescriptor& descriptor,
        std::span<const ComponentField> fields, const void* defaults,
        uint32_t firstOrder = 0) {
        uint32_t order = firstOrder;
        for (const ComponentField& field : fields) {
            EditorPropertyDescriptor property;
            if (const auto id = PropertyId::parse(field.property)) property.id = *id;
            property.displayName = std::string(field.label);
            property.displayOrder = order++;
            const std::byte* source =
                static_cast<const std::byte*>(defaults) + field.offset;
            switch (field.kind) {
            case ComponentFieldKind::Boolean: {
                bool value = false;
                std::memcpy(&value, source, sizeof(value));
                property.valueType = PropertyValueType::Boolean;
                property.defaultValue = value;
                property.valueSize = sizeof(bool);
                break;
            }
            case ComponentFieldKind::Int32:
            case ComponentFieldKind::Enum: {
                int32_t value = 0;
                std::memcpy(&value, source, sizeof(value));
                property.valueType = field.kind == ComponentFieldKind::Enum
                    ? PropertyValueType::Enum : PropertyValueType::Int32;
                property.defaultValue = value;
                property.valueSize = sizeof(int32_t);
                if (field.kind == ComponentFieldKind::Int32) {
                    property.minimum = field.minimum;
                    property.maximum = field.maximum;
                }
                for (const std::string_view label : field.enumLabels)
                    property.enumLabels.emplace_back(label);
                break;
            }
            case ComponentFieldKind::Float32: {
                float value = 0.0f;
                std::memcpy(&value, source, sizeof(value));
                property.valueType = PropertyValueType::Float32;
                property.defaultValue = value;
                property.valueSize = sizeof(float);
                property.minimum = field.minimum;
                property.maximum = field.maximum;
                break;
            }
            case ComponentFieldKind::Float32x3: {
                std::array<float, 3> value{};
                std::memcpy(value.data(), source, sizeof(value));
                property.valueType = PropertyValueType::Float32x3;
                property.defaultValue = value;
                property.valueSize = sizeof(value);
                // The editor registry accepts ranges on scalars only; the table
                // range still validates vectors on load and cook.
                break;
            }
            case ComponentFieldKind::AssetReference:   // M9c C5c
                property.valueType = PropertyValueType::AssetReference;
                property.valueSize = sizeof(AssetGuid);
                property.nullable = true;   // as the runtime property (nil = none)
                break;
            }
            const size_t offset = field.offset;
            property.getMutable = [offset](void* component) -> void* {
                return component ? static_cast<std::byte*>(component) + offset : nullptr;
            };
            descriptor.properties.push_back(std::move(property));
        }
    }

} // namespace Iridium
