#pragma once

#include "scene/runtime/RuntimeComponentRegistry.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Iridium {

    class CookedComponentWriter;
    class CookedComponentReader;

    // M9c C1: one declaration per field drives the runtime registry properties, the
    // source JSON codec, the cooked encoding, validation and the editor descriptors of
    // a component made of plain scalar fields (camera, post-process volume and effect
    // components). Each layer used to repeat the field list by hand; the table keeps
    // them from drifting. The component must be standard-layout; fields are addressed
    // by offset. Enum fields are stored as a 32-bit enum and range-checked against
    // their label count. Float and integer fields carry an inclusive finite range.
    enum class ComponentFieldKind : uint8_t {
        Boolean,
        Int32,
        Enum,
        Float32,
        Float32x3,
        AssetReference,   // M9c C5c: an AssetGuid (nil = none), optional
    };

    struct ComponentField {
        std::string_view property;    // stable lower_snake PropertyId
        std::string_view sourceName;  // camelCase source JSON key
        std::string_view label;       // editor display name
        ComponentFieldKind kind = ComponentFieldKind::Float32;
        size_t offset = 0;
        float minimum = 0.0f;         // Float32/Int32/Float32x3 (per component)
        float maximum = 0.0f;
        std::span<const std::string_view> enumLabels;  // Enum only
    };

    // Properties in table order, serialization orders firstOrder, firstOrder + 1, ...
    // Defaults come from `defaults` (a default-constructed component).
    [[nodiscard]] std::vector<PropertyDescriptor> componentFieldProperties(
        std::span<const ComponentField> fields, const void* defaults,
        uint32_t firstOrder = 0);

    // Finite and inside each field's range; enums inside their label count.
    [[nodiscard]] bool componentFieldsValid(
        std::span<const ComponentField> fields, const void* value);

    // Writes or reads the fields in table order (no finish(): the caller owns it).
    [[nodiscard]] bool encodeComponentFields(std::span<const ComponentField> fields,
        const void* value, CookedComponentWriter& writer);
    [[nodiscard]] bool decodeComponentFields(std::span<const ComponentField> fields,
        void* value, CookedComponentReader& reader);

    // Field-wise equality (padding never compared).
    [[nodiscard]] bool componentFieldsEqual(std::span<const ComponentField> fields,
        const void* lhs, const void* rhs);
    // Copies into `target` every field that differs between `before` and `after`
    // (an edit applied to other selected components without touching the fields
    // the user did not change).
    void copyChangedComponentFields(std::span<const ComponentField> fields,
        const void* before, const void* after, void* target);

    template <typename T>
    [[nodiscard]] const std::byte* componentFieldAddress(
        const T& value, const ComponentField& field) {
        return reinterpret_cast<const std::byte*>(&value) + field.offset;
    }

} // namespace Iridium

// Field declaration helpers for component tables (offsetof needs the type name).
#define IRIDIUM_FIELD_BOOL(Type, member, property, source, label) \
    ::Iridium::ComponentField{ property, source, label, \
        ::Iridium::ComponentFieldKind::Boolean, offsetof(Type, member) }
#define IRIDIUM_FIELD_INT(Type, member, property, source, label, lo, hi) \
    ::Iridium::ComponentField{ property, source, label, \
        ::Iridium::ComponentFieldKind::Int32, offsetof(Type, member), \
        static_cast<float>(lo), static_cast<float>(hi) }
#define IRIDIUM_FIELD_FLOAT(Type, member, property, source, label, lo, hi) \
    ::Iridium::ComponentField{ property, source, label, \
        ::Iridium::ComponentFieldKind::Float32, offsetof(Type, member), \
        static_cast<float>(lo), static_cast<float>(hi) }
#define IRIDIUM_FIELD_VEC3(Type, member, property, source, label, lo, hi) \
    ::Iridium::ComponentField{ property, source, label, \
        ::Iridium::ComponentFieldKind::Float32x3, offsetof(Type, member), \
        static_cast<float>(lo), static_cast<float>(hi) }
#define IRIDIUM_FIELD_ASSET(Type, member, property, source, label) \
    ::Iridium::ComponentField{ property, source, label, \
        ::Iridium::ComponentFieldKind::AssetReference, offsetof(Type, member) }
#define IRIDIUM_FIELD_ENUM(Type, member, property, source, label, labels) \
    ::Iridium::ComponentField{ property, source, label, \
        ::Iridium::ComponentFieldKind::Enum, offsetof(Type, member), 0.0f, 0.0f, \
        std::span<const std::string_view>(labels) }
