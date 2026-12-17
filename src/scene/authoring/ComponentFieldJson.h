#pragma once

#include "ecs/Registry.h"
#include "scene/authoring/CoreComponentCodecs.h"
#include "scene/runtime/ComponentFieldTable.h"
#include "scene/runtime/CoreComponentRegistry.h"
#include "scene/runtime/CookedComponentIO.h"

#include <span>
#include <string>
#include <vector>

namespace Iridium {

    class SceneIdentityMap;
    class SceneReferenceState;

    // M9c C1: source JSON for field-table components (see ComponentFieldTable.h).
    // Missing keys keep the component's current (default) value; a present key of
    // the wrong JSON type is an error, never a silent default.
    void serializeComponentFields(std::span<const ComponentField> fields,
        const void* value, SourceJson& data);
    [[nodiscard]] bool deserializeComponentFields(
        std::span<const ComponentField> fields, void* value, const SourceJson& data,
        std::string& error);
    [[nodiscard]] std::vector<SourcePropertyBinding> componentFieldBindings(
        std::span<const ComponentField> fields);

    // Every registry/source/cooked callback of a field-table component T. Fields()
    // returns its table; Valid() adds cross-field rules on top of the table ranges.
    template <typename T, std::span<const ComponentField> (*Fields)(),
        bool (*Valid)(const T&)>
    struct FieldTableComponentAdapter {
        static const T* find(const Registry& registry, Entity entity) {
            const auto* pool = registry.findPool<T>();
            return pool && pool->has(entity) ? &pool->get(entity) : nullptr;
        }

        static bool serialize(const Registry& registry, Entity entity,
            const SceneIdentityMap&, SourceJson& data, std::string&) {
            const T* value = find(registry, entity);
            if (!value) { data = nullptr; return true; }
            if (!data.is_object()) data = SourceJson::object();
            serializeComponentFields(Fields(), value, data);
            return true;
        }

        static bool deserialize(Registry& registry, Entity entity,
            const SourceJson& data, std::string& error) {
            if (!data.is_object()) { error = "Component data must be an object"; return false; }
            T& value = registry.addComponent<T>(entity);
            return deserializeComponentFields(Fields(), &value, data, error);
        }

        static bool validateSource(const SourceJson& data, std::string& error) {
            if (!data.is_object()) { error = "Component data must be an object"; return false; }
            T value{};
            if (!deserializeComponentFields(Fields(), &value, data, error)) return false;
            if (!Valid(value)) {
                error = "Component settings are outside their supported finite domains";
                return false;
            }
            return true;
        }

        static bool validateRuntime(const Registry& registry, Entity entity) {
            const T* value = find(registry, entity);
            return value && Valid(*value);
        }

        static bool encode(const Registry& registry, Entity entity,
            CookedComponentWriter& writer) {
            const T* value = find(registry, entity);
            return value && Valid(*value) &&
                encodeComponentFields(Fields(), value, writer);
        }

        static bool decode(Registry& registry, Entity entity,
            CookedComponentReader& reader) {
            T& value = registry.addComponent<T>(entity);
            return decodeComponentFields(Fields(), &value, reader) &&
                reader.finish() && Valid(value);
        }

        static bool resolveNone(Registry&, Entity, const SceneIdentityMap&,
            SceneReferenceState&) { return true; }

        [[nodiscard]] static RuntimeComponentCallbacks runtimeCallbacks() {
            return { resolveNone, validateRuntime, encode, decode };
        }
        [[nodiscard]] static SourceComponentCallbacks sourceCallbacks() {
            return { serialize, deserialize, validateSource };
        }
    };

} // namespace Iridium
