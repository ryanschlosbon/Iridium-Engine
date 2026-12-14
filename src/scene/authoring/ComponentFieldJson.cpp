#include "scene/authoring/ComponentFieldJson.h"

#include <array>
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

        [[nodiscard]] bool typeError(const ComponentField& field, const char* expected,
            std::string& error) {
            error = "Property '" + std::string(field.sourceName) + "' must be " +
                expected;
            return false;
        }

    } // namespace

    void serializeComponentFields(std::span<const ComponentField> fields,
        const void* value, SourceJson& data) {
        for (const ComponentField& field : fields) {
            const std::string key(field.sourceName);
            switch (field.kind) {
            case ComponentFieldKind::Boolean:
                data[key] = load<bool>(value, field);
                break;
            case ComponentFieldKind::Int32:
            case ComponentFieldKind::Enum:
                data[key] = load<int32_t>(value, field);
                break;
            case ComponentFieldKind::Float32:
                data[key] = load<float>(value, field);
                break;
            case ComponentFieldKind::Float32x3: {
                const auto vector = load<std::array<float, 3>>(value, field);
                data[key] = { vector[0], vector[1], vector[2] };
                break;
            }
            }
        }
    }

    bool deserializeComponentFields(std::span<const ComponentField> fields,
        void* value, const SourceJson& data, std::string& error) {
        for (const ComponentField& field : fields) {
            const auto found = data.find(std::string(field.sourceName));
            if (found == data.end()) continue;
            const SourceJson& item = *found;
            switch (field.kind) {
            case ComponentFieldKind::Boolean:
                if (!item.is_boolean()) return typeError(field, "a boolean", error);
                store(value, field, item.get<bool>());
                break;
            case ComponentFieldKind::Int32:
            case ComponentFieldKind::Enum:
                if (!item.is_number_integer())
                    return typeError(field, "an integer", error);
                store(value, field, item.get<int32_t>());
                break;
            case ComponentFieldKind::Float32:
                if (!item.is_number()) return typeError(field, "a number", error);
                store(value, field, item.get<float>());
                break;
            case ComponentFieldKind::Float32x3: {
                if (!item.is_array() || item.size() != 3 || !item[0].is_number() ||
                    !item[1].is_number() || !item[2].is_number())
                    return typeError(field, "an array of three numbers", error);
                const std::array<float, 3> vector{ item[0].get<float>(),
                    item[1].get<float>(), item[2].get<float>() };
                store(value, field, vector);
                break;
            }
            }
        }
        return true;
    }

    std::vector<SourcePropertyBinding> componentFieldBindings(
        std::span<const ComponentField> fields) {
        std::vector<SourcePropertyBinding> bindings;
        bindings.reserve(fields.size());
        for (const ComponentField& field : fields)
            bindings.push_back({ *PropertyId::parse(field.property),
                std::string(field.sourceName) });
        return bindings;
    }

} // namespace Iridium
