#include "scene/runtime/ComponentFieldTable.h"

#include "core/types/AssetGuid.h"
#include "scene/runtime/CookedComponentIO.h"
#include "scene/runtime/SceneReferenceState.h"

#include <array>
#include <cmath>
#include <cstring>

namespace Iridium {
    namespace {

        template <typename T>
        [[nodiscard]] T load(const void* value, const ComponentField& field) {
            T result{};
            std::memcpy(&result,
                static_cast<const std::byte*>(value) + field.offset, sizeof(T));
            return result;
        }

        template <typename T>
        void store(void* value, const ComponentField& field, const T& result) {
            std::memcpy(static_cast<std::byte*>(value) + field.offset, &result,
                sizeof(T));
        }

        [[nodiscard]] bool inRange(float value, const ComponentField& field) {
            return std::isfinite(value) && value >= field.minimum &&
                value <= field.maximum;
        }

    } // namespace

    std::vector<PropertyDescriptor> componentFieldProperties(
        std::span<const ComponentField> fields, const void* defaults,
        uint32_t firstOrder) {
        std::vector<PropertyDescriptor> properties;
        properties.reserve(fields.size());
        uint32_t order = firstOrder;
        for (const ComponentField& field : fields) {
            PropertyDescriptor descriptor;
            descriptor.id = *PropertyId::parse(field.property);
            descriptor.serializationOrder = order++;
            switch (field.kind) {
            case ComponentFieldKind::Boolean:
                descriptor.valueType = PropertyValueType::Boolean;
                descriptor.defaultValue = load<bool>(defaults, field);
                break;
            case ComponentFieldKind::Int32:
                descriptor.valueType = PropertyValueType::Int32;
                descriptor.defaultValue = load<int32_t>(defaults, field);
                break;
            case ComponentFieldKind::Enum:
                descriptor.valueType = PropertyValueType::Enum;
                descriptor.defaultValue = load<int32_t>(defaults, field);
                break;
            case ComponentFieldKind::Float32:
                descriptor.valueType = PropertyValueType::Float32;
                descriptor.defaultValue = load<float>(defaults, field);
                break;
            case ComponentFieldKind::Float32x3:
                descriptor.valueType = PropertyValueType::Float32x3;
                descriptor.defaultValue = load<std::array<float, 3>>(defaults, field);
                break;
            case ComponentFieldKind::AssetReference:
                descriptor.valueType = PropertyValueType::AssetReference;
                descriptor.referenceKind = PropertyReferenceKind::Asset;
                descriptor.nullable = true;
                descriptor.defaultValue = nullptr;
                break;
            }
            properties.push_back(std::move(descriptor));
        }
        return properties;
    }

    bool componentFieldsValid(std::span<const ComponentField> fields,
        const void* value) {
        for (const ComponentField& field : fields) {
            switch (field.kind) {
            case ComponentFieldKind::Boolean:
                break;
            case ComponentFieldKind::Int32: {
                const auto number = static_cast<float>(load<int32_t>(value, field));
                if (!inRange(number, field)) return false;
                break;
            }
            case ComponentFieldKind::Enum: {
                const int32_t number = load<int32_t>(value, field);
                if (number < 0 ||
                    static_cast<size_t>(number) >= field.enumLabels.size())
                    return false;
                break;
            }
            case ComponentFieldKind::Float32:
                if (!inRange(load<float>(value, field), field)) return false;
                break;
            case ComponentFieldKind::Float32x3:
                for (const float component : load<std::array<float, 3>>(value, field))
                    if (!inRange(component, field)) return false;
                break;
            case ComponentFieldKind::AssetReference:
                break;   // nil or any GUID; resolution reports missing assets
            }
        }
        return true;
    }

    namespace {
        [[nodiscard]] size_t fieldSize(ComponentFieldKind kind) {
            switch (kind) {
            case ComponentFieldKind::Boolean: return sizeof(bool);
            case ComponentFieldKind::Int32:
            case ComponentFieldKind::Enum: return sizeof(int32_t);
            case ComponentFieldKind::Float32: return sizeof(float);
            case ComponentFieldKind::Float32x3: return 3 * sizeof(float);
            case ComponentFieldKind::AssetReference: return sizeof(AssetGuid);
            }
            return 0;
        }
    } // namespace

    bool componentFieldsEqual(std::span<const ComponentField> fields,
        const void* lhs, const void* rhs) {
        for (const ComponentField& field : fields) {
            if (std::memcmp(static_cast<const std::byte*>(lhs) + field.offset,
                    static_cast<const std::byte*>(rhs) + field.offset,
                    fieldSize(field.kind)) != 0) return false;
        }
        return true;
    }

    void copyChangedComponentFields(std::span<const ComponentField> fields,
        const void* before, const void* after, void* target) {
        for (const ComponentField& field : fields) {
            const size_t size = fieldSize(field.kind);
            const auto* from = static_cast<const std::byte*>(after) + field.offset;
            if (std::memcmp(static_cast<const std::byte*>(before) + field.offset,
                    from, size) != 0)
                std::memcpy(static_cast<std::byte*>(target) + field.offset, from, size);
        }
    }

    bool encodeComponentFields(std::span<const ComponentField> fields,
        const void* value, CookedComponentWriter& writer) {
        for (const ComponentField& field : fields) {
            bool written = false;
            switch (field.kind) {
            case ComponentFieldKind::Boolean:
                written = writer.writeBoolean(load<bool>(value, field));
                break;
            case ComponentFieldKind::Int32:
            case ComponentFieldKind::Enum:
                written = writer.writeInt32(load<int32_t>(value, field));
                break;
            case ComponentFieldKind::Float32:
                written = writer.writeFloat32(load<float>(value, field));
                break;
            case ComponentFieldKind::Float32x3: {
                const auto vector = load<std::array<float, 3>>(value, field);
                written = writer.writeFloat32(vector[0]) &&
                    writer.writeFloat32(vector[1]) && writer.writeFloat32(vector[2]);
                break;
            }
            case ComponentFieldKind::AssetReference:
                written = writer.writeAssetReference(load<AssetGuid>(value, field));
                break;
            }
            if (!written) return false;
        }
        return true;
    }

    bool decodeComponentFields(std::span<const ComponentField> fields,
        void* value, CookedComponentReader& reader) {
        for (const ComponentField& field : fields) {
            switch (field.kind) {
            case ComponentFieldKind::Boolean: {
                bool result = false;
                if (!reader.readBoolean(result)) return false;
                store(value, field, result);
                break;
            }
            case ComponentFieldKind::Int32:
            case ComponentFieldKind::Enum: {
                int32_t result = 0;
                if (!reader.readInt32(result)) return false;
                store(value, field, result);
                break;
            }
            case ComponentFieldKind::Float32: {
                float result = 0.0f;
                if (!reader.readFloat32(result)) return false;
                store(value, field, result);
                break;
            }
            case ComponentFieldKind::Float32x3: {
                std::array<float, 3> result{};
                if (!reader.readFloat32(result[0]) || !reader.readFloat32(result[1]) ||
                    !reader.readFloat32(result[2])) return false;
                store(value, field, result);
                break;
            }
            case ComponentFieldKind::AssetReference: {
                AssetGuid result{};
                if (!reader.readAssetReference(field.property, false,
                        StableReferenceKind::Asset, result)) return false;
                store(value, field, result);
                break;
            }
            }
        }
        return true;
    }

} // namespace Iridium
