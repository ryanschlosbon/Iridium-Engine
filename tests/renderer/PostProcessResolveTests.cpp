// M9c C1c: post-process volume resolution (weights, blending order, determinism,
// camera-attached effects, identity with no volume).
#include "extraction/PostProcessResolve.h"

#include "ecs/Registry.h"
#include "scene/SceneWorld.h"
#include "scene/components/PostProcessComponents.h"
#include "scene/components/TransformComponent.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string_view>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    [[nodiscard]] bool near(float lhs, float rhs, float tolerance = 1.0e-6f) {
        return std::abs(lhs - rhs) <= tolerance;
    }

    Iridium::SceneEntityUuid uuid(uint8_t last) {
        Iridium::SceneEntityUuid::Bytes bytes{ 0x01, 0x9f, 0xb7, 0xd3, 0x09, 0xc1,
            0x70, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, last };
        return Iridium::SceneEntityUuid(bytes);
    }

    Entity addVolume(Iridium::SceneWorld& world, uint8_t id,
        Iridium::PostProcessVolumeComponent volume, glm::mat4 transform = glm::mat4(1.0f)) {
        const Entity entity = world.createEntity(uuid(id));
        auto& registry = world.registry();
        registry.addComponent<TransformComponent>(entity).worldMatrix = transform;
        registry.addComponent<Iridium::PostProcessVolumeComponent>(entity, volume);
        return entity;
    }

    Iridium::PostBloomComponent bloomIntensity(float value) {
        Iridium::PostBloomComponent bloom{};
        bloom.overrideIntensity = true;
        bloom.intensity = value;
        return bloom;
    }

    bool identityWithoutVolumes() {
        Iridium::SceneWorld world;
        Iridium::PostProcessResolver resolver;
        const auto& overrides = resolver.resolve(world, glm::vec3(1.0f, 2.0f, 3.0f));
        CHECK(overrides.contributors == 0);
        CHECK(overrides.exposureEv.identity() && overrides.bloomIntensity.identity());
        // Applying identity overrides is bit-exact (the frozen route's guarantee).
        Iridium::BloomSettings bloom{};
        bloom.intensity = 0.0891f;
        bloom.radius = 0.6123f;
        const Iridium::BloomSettings applied = overrides.apply(bloom);
        CHECK(std::memcmp(&applied.intensity, &bloom.intensity, sizeof(float)) == 0);
        CHECK(std::memcmp(&applied.radius, &bloom.radius, sizeof(float)) == 0);
        CHECK(overrides.apply(Iridium::AutoExposureSettings{}) ==
            Iridium::AutoExposureSettings{});
        const float ev = 1.024f;
        const float exposure = overrides.exposureEv.apply(ev);
        CHECK(std::memcmp(&exposure, &ev, sizeof(float)) == 0);
        return true;
    }

    bool shapeWeights() {
        Iridium::PostProcessVolumeComponent box{};
        box.shape = Iridium::PostProcessVolumeShape::Box;
        box.boxHalfExtentsMeters = glm::vec3(2.0f, 1.0f, 1.0f);
        box.blendDistanceMeters = 2.0f;
        const glm::mat4 at = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, 0.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 10.0f, 0.0f, 0.0f }), 1.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 12.0f, 1.0f, 0.0f }), 1.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 13.0f, 0.0f, 0.0f }), 0.5f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, at, { 15.0f, 0.0f, 0.0f }), 0.0f));
        // Transform scale is ignored (rigid frame); rotation is not.
        const glm::mat4 scaled = glm::scale(at, glm::vec3(10.0f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, scaled, { 13.0f, 0.0f, 0.0f }), 0.5f));
        const glm::mat4 turned = glm::rotate(at, glm::radians(90.0f), glm::vec3(0, 1, 0));
        CHECK(near(Iridium::postProcessVolumeWeight(box, turned, { 10.0f, 0.0f, 2.0f }), 1.0f));
        // Turned 90 degrees, world x runs along the box's short (1 m) local axis.
        CHECK(near(Iridium::postProcessVolumeWeight(box, turned, { 12.0f, 0.0f, 0.0f }), 0.5f));
        CHECK(near(Iridium::postProcessVolumeWeight(box, turned, { 13.0f, 0.0f, 0.0f }), 0.0f));
        // Sphere, a zero blend distance (hard edge) and the blend weight.
        Iridium::PostProcessVolumeComponent sphere{};
        sphere.shape = Iridium::PostProcessVolumeShape::Sphere;
        sphere.sphereRadiusMeters = 3.0f;
        sphere.blendDistanceMeters = 0.0f;
        sphere.blendWeight = 0.25f;
        CHECK(near(Iridium::postProcessVolumeWeight(sphere, glm::mat4(1.0f), { 0, 2.9f, 0 }), 0.25f));
        CHECK(near(Iridium::postProcessVolumeWeight(sphere, glm::mat4(1.0f), { 0, 3.1f, 0 }), 0.0f));
        // Global, disabled and invalid volumes.
        Iridium::PostProcessVolumeComponent global{};
        global.blendWeight = 0.75f;
        CHECK(near(Iridium::postProcessVolumeWeight(global, at, { 1e6f, 0, 0 }), 0.75f));
        global.enabled = false;
        CHECK(Iridium::postProcessVolumeWeight(global, at, {}) == 0.0f);
        Iridium::PostProcessVolumeComponent invalid{};
        invalid.blendWeight = 2.0f;
        CHECK(Iridium::postProcessVolumeWeight(invalid, at, {}) == 0.0f);
        return true;
    }

    bool priorityOrderAndPartialOverrides() {
        Iridium::SceneWorld world;
        Iridium::PostProcessVolumeComponent low{};
        low.priority = 0;
        low.blendWeight = 0.5f;
        Iridium::PostProcessVolumeComponent high{};
        high.priority = 5;
        high.blendWeight = 0.5f;
        // Created high first: order must follow priority, not creation.
        const Entity highEntity = addVolume(world, 2, high);
        const Entity lowEntity = addVolume(world, 1, low);
        auto& registry = world.registry();
        registry.addComponent<Iridium::PostBloomComponent>(highEntity, bloomIntensity(0.3f));
        auto lowBloom = bloomIntensity(0.1f);
        lowBloom.overrideRadius = true;
        lowBloom.radius = 0.9f;
        registry.addComponent<Iridium::PostBloomComponent>(lowEntity, lowBloom);
        Iridium::PostProcessResolver resolver;
        const auto& overrides = resolver.resolve(world, {});
        CHECK(overrides.contributors == 2);
        Iridium::BloomSettings base{};
        base.intensity = 0.04f;
        base.radius = 0.6f;
        const auto applied = overrides.apply(base);
        // lerp(lerp(0.04, 0.1, 0.5), 0.3, 0.5) = 0.185 (the reverse order gives 0.135).
        CHECK(near(applied.intensity, 0.185f));
        // Only the low volume overrides the radius: lerp(0.6, 0.9, 0.5).
        CHECK(near(applied.radius, 0.75f));
        // Fields nobody overrides stay identity.
        CHECK(overrides.bloomThreshold.identity() && overrides.exposureEv.identity());
        return true;
    }

    bool deterministicAcrossCreationOrder() {
        const auto build = [](bool reversed) {
            Iridium::SceneWorld world;
            std::array<uint8_t, 4> ids{ 4, 3, 2, 1 };
            if (reversed) ids = { 1, 2, 3, 4 };
            for (const uint8_t id : ids) {
                Iridium::PostProcessVolumeComponent volume{};
                volume.priority = 1;   // all tie: the UUID decides
                volume.blendWeight = 0.3f + 0.1f * static_cast<float>(id);
                const Entity entity = addVolume(world, id, volume);
                Iridium::PostExposureComponent exposure{};
                exposure.overrideCompensation = true;
                exposure.compensationEv = static_cast<float>(id);
                world.registry().addComponent<Iridium::PostExposureComponent>(entity, exposure);
            }
            Iridium::PostProcessResolver resolver;
            return resolver.resolve(world, {});
        };
        const auto first = build(false);
        const auto second = build(true);
        CHECK(std::memcmp(&first.exposureEv, &second.exposureEv,
            sizeof(Iridium::PostOverride)) == 0);
        CHECK(first.contributors == 4);
        return true;
    }

    bool cameraEffectsApplyLast() {
        Iridium::SceneWorld world;
        Iridium::PostProcessVolumeComponent volume{};
        volume.priority = 100;
        const Entity volumeEntity = addVolume(world, 1, volume);
        world.registry().addComponent<Iridium::PostBloomComponent>(volumeEntity,
            bloomIntensity(0.5f));
        const Entity camera = world.createEntity(uuid(9));
        world.registry().addComponent<Iridium::PostBloomComponent>(camera,
            bloomIntensity(0.02f));
        Iridium::PostProcessResolver resolver;
        const auto& overrides = resolver.resolve(world, {}, camera);
        CHECK(overrides.contributors == 2);
        CHECK(near(overrides.apply(Iridium::BloomSettings{}).intensity, 0.02f));
        // Reusing the resolver gives the same result (state is reset per resolve).
        const auto again = resolver.resolve(world, {}, camera);
        CHECK(std::memcmp(&again.bloomIntensity, &overrides.bloomIntensity,
            sizeof(Iridium::PostOverride)) == 0);
        return true;
    }

    // M9c C5b: grading blends per group from the identity grade; white balance in
    // mireds; the camera's grade applies last; no grading volume = the identity.
    bool gradingBlends() {
        Iridium::SceneWorld world;
        Iridium::PostProcessVolumeComponent volume{};
        volume.blendWeight = 0.5f;
        const Entity entity = addVolume(world, 1, volume);
        Iridium::PostGradingComponent grading{};
        grading.overrideContrast = true;
        grading.contrast = 2.0f;
        grading.overrideWhiteBalance = true;
        grading.temperatureKelvin = 3200.0f;
        grading.saturation = 3.0f;   // not overridden: ignored
        world.registry().addComponent<Iridium::PostGradingComponent>(entity, grading);
        Iridium::PostProcessResolver resolver;
        Iridium::PostProcessOverrides overrides = resolver.resolve(world, {});
        Iridium::Color::ColorGrade g = overrides.volumeGrade();
        CHECK(near(g.contrast, 1.5f, 1e-5f));
        CHECK(g.saturation == 1.0f && g.slope == glm::vec3(1.0f));
        const float mired = 0.5f * (1.0e6f / 6504.0f) + 0.5f * (1.0e6f / 3200.0f);
        CHECK(near(g.temperatureKelvin, 1.0e6f / mired, 0.5f));
        // The camera's own grade overrides at full weight.
        const Entity camera = world.createEntity(uuid(9));
        Iridium::PostGradingComponent cameraGrade{};
        cameraGrade.overrideContrast = true;
        cameraGrade.contrast = 0.8f;
        world.registry().addComponent<Iridium::PostGradingComponent>(camera, cameraGrade);
        overrides = resolver.resolve(world, {}, camera);
        CHECK(near(overrides.volumeGrade().contrast, 0.8f, 1e-6f));
        // No volume: exactly the identity (the table stays off).
        Iridium::SceneWorld empty;
        CHECK(resolver.resolve(empty, {}).volumeGrade().isIdentity());
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "identity without volumes", identityWithoutVolumes },
        std::pair{ "shape weights", shapeWeights },
        std::pair{ "priority order and partial overrides", priorityOrderAndPartialOverrides },
        std::pair{ "deterministic across creation order", deterministicAcrossCreationOrder },
        std::pair{ "camera effects apply last", cameraEffectsApplyLast },
        std::pair{ "grading blends", gradingBlends },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
