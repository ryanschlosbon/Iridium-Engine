// M9c C1b: active-camera selection and the view of a camera entity.
#include "extraction/ViewCameraResolve.h"

#include "ecs/Registry.h"
#include "extraction/RenderExtractor.h"
#include "scene/SceneWorld.h"
#include "scene/components/CameraComponent.h"
#include "scene/components/TransformComponent.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <iostream>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    [[nodiscard]] bool near(float lhs, float rhs, float tolerance = 1.0e-5f) {
        return std::abs(lhs - rhs) <= tolerance;
    }
    [[nodiscard]] bool near(glm::vec3 lhs, glm::vec3 rhs) {
        return near(lhs.x, rhs.x) && near(lhs.y, rhs.y) && near(lhs.z, rhs.z);
    }

    Iridium::SceneEntityUuid uuid(uint8_t last) {
        Iridium::SceneEntityUuid::Bytes bytes{ 0x01, 0x9f, 0xb7, 0xd3, 0x09, 0xc1,
            0x70, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, last };
        return Iridium::SceneEntityUuid(bytes);
    }

    Entity addCamera(Iridium::SceneWorld& world, uint8_t id, int32_t priority,
        bool enabled = true) {
        const Entity entity = world.createEntity(uuid(id));
        world.registry().addComponent<TransformComponent>(entity);
        Iridium::CameraComponent camera{};
        camera.priority = priority;
        camera.enabled = enabled;
        world.registry().addComponent<Iridium::CameraComponent>(entity, camera);
        return entity;
    }

    bool selectsByPriorityThenUuid() {
        Iridium::SceneWorld empty;
        CHECK(Iridium::selectActiveCamera(empty).isNull());

        Iridium::SceneWorld world;
        addCamera(world, 5, 1);
        const Entity tieLow = addCamera(world, 2, 3);
        addCamera(world, 1, 3, false);       // highest UUID rank but disabled
        addCamera(world, 9, 3);
        CHECK(Iridium::selectActiveCamera(world) == tieLow);
        const Entity top = addCamera(world, 7, 10);
        CHECK(Iridium::selectActiveCamera(world) == top);
        // An invalid camera never wins.
        world.registry().getComponent<Iridium::CameraComponent>(top).farMeters = 0.01f;
        CHECK(Iridium::selectActiveCamera(world) == tieLow);
        return true;
    }

    bool viewFromCameraEntity() {
        Iridium::CameraComponent camera{};
        camera.sensorHeightMm = 24.0f;
        camera.focalLengthMm = 50.0f;
        camera.nearMeters = 0.05f;
        camera.farMeters = 500.0f;
        // Turned 90 degrees about +Y: local -Z looks along world -X. Scale is ignored.
        glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f));
        world = glm::rotate(world, glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        world = glm::scale(world, glm::vec3(3.0f));
        Iridium::RenderCamera view{};
        CHECK(Iridium::renderCameraFromEntity(camera, world, view));
        CHECK(near(view.position, { 1.0f, 2.0f, 3.0f }));
        CHECK(near(view.front, { -1.0f, 0.0f, 0.0f }));
        CHECK(near(view.up, { 0.0f, 1.0f, 0.0f }));
        // 50 mm on a 24 mm sensor: 2 atan(12 / 50) = 26.99 degrees.
        CHECK(near(view.verticalFovDegrees, 26.9915f, 1.0e-3f));
        CHECK(near(view.nearPlane, 0.05f) && near(view.farPlane, 500.0f));
        CHECK(!Iridium::renderCameraFromEntity(camera, glm::mat4(0.0f), view));
        return true;
    }

    bool physicalExposureFollowsSwitches() {
        Iridium::CameraComponent camera{};
        CHECK(!Iridium::physicalExposureOf(camera).active);   // off by default
        camera.physicalEnabled = true;
        camera.apertureFNumber = 16.0f;
        camera.shutterSeconds = 0.01f;
        camera.iso = 100.0f;
        camera.exposureInfluence = 0.5f;
        const auto inputs = Iridium::physicalExposureOf(camera);
        CHECK(inputs.active && near(inputs.ev100, 14.6438562f, 1.0e-4f) &&
            near(inputs.influence, 0.5f));
        camera.driveExposure = false;
        CHECK(!Iridium::physicalExposureOf(camera).active);
        camera.driveExposure = true;
        camera.exposureInfluence = 0.0f;
        CHECK(!Iridium::physicalExposureOf(camera).active);
        camera.exposureInfluence = 1.0f;
        camera.enabled = false;
        CHECK(!Iridium::physicalExposureOf(camera).active);
        return true;
    }

    // M9c C9: the natural vignette follows its switch and strength; the aperture shape
    // (for the flare) whenever the true settings are on.
    bool physicalLensFollowsSwitches() {
        Iridium::CameraComponent camera{};
        Iridium::PhysicalLensInputs lens = Iridium::physicalLensOf(camera);
        CHECK(!lens.vignette && !lens.aperture);   // off by default
        camera.physicalEnabled = true;
        camera.apertureFNumber = 2.0f;
        camera.apertureBlades = 5;
        camera.vignetteStrength = 0.5f;
        lens = Iridium::physicalLensOf(camera);
        CHECK(lens.vignette && near(lens.vignetteStrength, 0.5f) && near(lens.fNumber, 2.0f));
        CHECK(lens.aperture && lens.apertureBlades == 5);
        camera.driveVignette = false;
        lens = Iridium::physicalLensOf(camera);
        CHECK(!lens.vignette && lens.aperture);
        camera.enabled = false;
        CHECK(!Iridium::physicalLensOf(camera).aperture);
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "selects by priority then UUID", selectsByPriorityThenUuid },
        std::pair{ "view from camera entity", viewFromCameraEntity },
        std::pair{ "physical exposure follows switches", physicalExposureFollowsSwitches },
        std::pair{ "physical lens follows switches", physicalLensFollowsSwitches },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
