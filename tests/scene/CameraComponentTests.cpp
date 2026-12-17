// M9c C1a: the scene camera component (field-table registry/source/cooked/editor
// layers) and the physical-camera math.
#include "scene/Components.h"
#include "scene/authoring/CookedSceneCompiler.h"
#include "scene/authoring/CoreSceneComponentAdapters.h"
#include "scene/authoring/SourceSceneDocument.h"
#include "scene/authoring/SourceSceneLoadTransaction.h"
#include "scene/components/PhysicalCamera.h"
#include "scene/runtime/CameraComponentFields.h"
#include "scene/runtime/CookedScene.h"
#include "scene/runtime/CoreComponentIds.h"

#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <ranges>
#include <set>
#include <string>
#include <string_view>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    constexpr std::string_view uuid1 = "019fb7d3-09c1-7000-8000-000000000001";
    constexpr std::string_view uuid2 = "019fb7d3-09c1-7000-8000-000000000002";

    [[nodiscard]] std::string sceneWithEntities(std::string_view entities) {
        return R"json({"format":"iridium.scene","schemaVersion":1,"name":"Camera","entities":)json" +
            std::string(entities) + "}";
    }

    template <typename StagedScene>
    [[nodiscard]] const Iridium::CameraComponent& camera(
        const StagedScene& staged, std::string_view uuid) {
        const Entity entity = *staged.world->identities().resolve(
            *Iridium::SceneEntityUuid::parse(uuid));
        return staged.world->registry().getComponent<Iridium::CameraComponent>(entity);
    }

    [[nodiscard]] bool near(float lhs, float rhs, float tolerance = 1.0e-5f) {
        return std::abs(lhs - rhs) <= tolerance;
    }

    bool fieldTableIsConsistent() {
        const auto fields = Iridium::cameraComponentFields();
        CHECK(fields.size() == 23);
        std::set<std::string_view> properties;
        std::set<std::string_view> sources;
        std::set<size_t> offsets;
        for (const auto& field : fields) {
            CHECK(properties.insert(field.property).second);
            CHECK(sources.insert(field.sourceName).second);
            CHECK(offsets.insert(field.offset).second);
            CHECK(Iridium::PropertyId::isValid(field.property));
            CHECK(!field.label.empty());
        }
        // Defaults: valid, and the true camera settings are off (owner decision).
        const Iridium::CameraComponent defaults{};
        CHECK(Iridium::cameraComponentValid(defaults));
        CHECK(!defaults.physicalEnabled);
        CHECK(!Iridium::PhysicalCamera::drivesExposure(defaults));
        CHECK(!Iridium::PhysicalCamera::drivesDepthOfField(defaults));
        CHECK(!Iridium::PhysicalCamera::drivesMotionBlur(defaults));
        CHECK(!Iridium::PhysicalCamera::drivesVignette(defaults));

        auto registries = Iridium::createCoreSceneRegistryBundle();
        CHECK(registries);
        const auto* descriptor = registries.runtime.find(
            *Iridium::ComponentTypeId::parse(Iridium::CoreCameraComponentId));
        CHECK(descriptor != nullptr);
        CHECK(descriptor->cookedSectionId.toString() == "CAM1");
        CHECK(descriptor->properties.size() == fields.size());
        return true;
    }

    bool domainsAreEnforced() {
        Iridium::CameraComponent value{};
        value.farMeters = value.nearMeters;
        CHECK(!Iridium::cameraComponentValid(value));
        value = {};
        value.apertureFNumber = std::numeric_limits<float>::quiet_NaN();
        CHECK(!Iridium::cameraComponentValid(value));
        value = {};
        value.exposureInfluence = 1.5f;
        CHECK(!Iridium::cameraComponentValid(value));
        value = {};
        value.apertureBlades = 33;
        CHECK(!Iridium::cameraComponentValid(value));

        auto registries = Iridium::createCoreSceneRegistryBundle();
        CHECK(registries);
        // A wrong JSON type is an error, not a silent default.
        const auto typed = Iridium::readSourceSceneSchema1(sceneWithEntities(R"json([
          {"uuid":")json" + std::string(uuid1) + R"json(","components":[
            {"id":"iridium.component.camera","version":1,"data":{
              "physicalEnabled":"yes"}}]}])json"),
            registries.runtime, registries.source);
        CHECK(!typed);
        const auto ranged = Iridium::readSourceSceneSchema1(sceneWithEntities(R"json([
          {"uuid":")json" + std::string(uuid1) + R"json(","components":[
            {"id":"iridium.component.camera","version":1,"data":{
              "nearMeters":5.0,"farMeters":1.0}}]}])json"),
            registries.runtime, registries.source);
        CHECK(!ranged);
        return true;
    }

    bool roundTripsAndCooksDeterministically() {
        auto registries = Iridium::createCoreSceneRegistryBundle();
        CHECK(registries);
        const std::string input = sceneWithEntities(R"json([
          {"uuid":")json" + std::string(uuid1) + R"json(","components":[
            {"id":"iridium.component.relationship","version":1,"data":{
              "parent":null,"siblingOrder":0}},
            {"id":"iridium.component.camera","version":1,"data":{
              "priority":3,"sensorWidthMm":23.5,"sensorHeightMm":15.6,
              "focalLengthMm":50.0,"nearMeters":0.05,"farMeters":5000.0,
              "physicalEnabled":true,"apertureFNumber":1.4,
              "shutterSeconds":0.004,"iso":400.0,"focusDistanceMeters":3.5,
              "apertureBlades":9,"bladeCurvature":0.5,"bladeRotationDegrees":12.0,
              "driveExposure":false,"exposureInfluence":0.25,
              "driveDepthOfField":true,"depthOfFieldStrength":2.0,
              "driveMotionBlur":true,"motionBlurStrength":0.5,
              "driveVignette":false,"vignetteStrength":0.75,
              "studioHint":"hero"}}]},
          {"uuid":")json" + std::string(uuid2) + R"json(","components":[
            {"id":"iridium.component.relationship","version":1,"data":{
              "parent":null,"siblingOrder":1}},
            {"id":"iridium.component.camera","version":1,"data":{}}]}
        ])json");
        const auto read = Iridium::readSourceSceneSchema1(
            input, registries.runtime, registries.source);
        if (!read)
            for (const auto& diagnostic : read.diagnostics)
                std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        CHECK(read);
        const auto written = Iridium::writeSourceSceneCanonical(
            *read.document, registries.runtime, registries.source);
        CHECK(written);
        // Unknown fields survive canonical writes.
        CHECK(Iridium::SourceJson::parse(*written.bytes).at("entities").at(0)
            .at("components").at(1).at("data").at("studioHint") == "hero");
        const auto reread = Iridium::readSourceSceneSchema1(
            *written.bytes, registries.runtime, registries.source);
        CHECK(reread);
        auto cookDocument = *reread.document;
        cookDocument.entities.at(0).components.at(1).data.erase("studioHint");
        auto staged = Iridium::stageSourceScene(
            std::move(cookDocument), registries.runtime, registries.source);
        CHECK(staged);
        const auto& authored = camera(*staged.staging, uuid1);
        CHECK(authored.priority == 3);
        CHECK(near(authored.focalLengthMm, 50.0f));
        CHECK(authored.physicalEnabled && !authored.driveExposure);
        CHECK(authored.apertureBlades == 9);
        const auto& defaulted = camera(*staged.staging, uuid2);
        CHECK(!defaulted.physicalEnabled);
        CHECK(near(defaulted.focalLengthMm, 29.0f));

        const Iridium::CookedSceneCompileInput cookInput{
            .sceneAssetGuid = *Iridium::AssetGuid::parse(
                "01890f4c-09c1-7000-8000-000000000001"),
            .sourceContentHash = std::string(64, 'a'),
            .canonicalContentHash = std::string(64, 'b'),
            .target = { .platform = "windows-x64", .profile = "debug",
                .qualityPolicy = "high" },
        };
        const auto first = Iridium::compileCookedScene(*staged.staging,
            registries.runtime, registries.source, cookInput);
        const auto second = Iridium::compileCookedScene(*staged.staging,
            registries.runtime, registries.source, cookInput);
        CHECK(first && second);
        const auto firstBlob = Iridium::serializeCookedArtifact(*first.artifact);
        const auto secondBlob = Iridium::serializeCookedArtifact(*second.artifact);
        CHECK(firstBlob.bytes == secondBlob.bytes);
        const auto loaded = Iridium::stageCookedScene(
            firstBlob.bytes, registries.runtime, {
                .expectedSceneAssetGuid = first.artifact->assetGuid,
                .expectedTarget = first.artifact->target,
                .expectedCookKey = first.artifact->cookKey,
                .expectedArtifactHash = firstBlob.artifactHash,
            });
        CHECK(loaded);
        const auto& cooked = camera(*loaded.staging, uuid1);
        CHECK(near(cooked.sensorWidthMm, 23.5f));
        CHECK(near(cooked.sensorHeightMm, 15.6f));
        CHECK(near(cooked.nearMeters, 0.05f));
        CHECK(near(cooked.farMeters, 5000.0f));
        CHECK(near(cooked.apertureFNumber, 1.4f));
        CHECK(near(cooked.shutterSeconds, 0.004f));
        CHECK(near(cooked.iso, 400.0f));
        CHECK(near(cooked.focusDistanceMeters, 3.5f));
        CHECK(near(cooked.bladeCurvature, 0.5f));
        CHECK(near(cooked.bladeRotationDegrees, 12.0f));
        CHECK(near(cooked.exposureInfluence, 0.25f));
        CHECK(near(cooked.depthOfFieldStrength, 2.0f));
        CHECK(near(cooked.motionBlurStrength, 0.5f));
        CHECK(near(cooked.vignetteStrength, 0.75f));
        CHECK(cooked.physicalEnabled && !cooked.driveExposure &&
            cooked.driveDepthOfField && cooked.driveMotionBlur &&
            !cooked.driveVignette && cooked.apertureBlades == 9 &&
            cooked.priority == 3 && cooked.enabled);
        return true;
    }

    bool physicalMathMatchesReferences() {
        using namespace Iridium::PhysicalCamera;
        // Sunny-16-class reference: f/16, 1/100 s, ISO 100 -> log2(25600).
        CHECK(near(ev100(16.0f, 0.01f, 100.0f), 14.6438562f, 1.0e-4f));
        // Doubling ISO lowers EV100 by one stop; halving the shutter raises it.
        CHECK(near(ev100(16.0f, 0.01f, 200.0f), 13.6438562f, 1.0e-4f));
        CHECK(near(ev100(16.0f, 0.005f, 100.0f), 15.6438562f, 1.0e-4f));
        // Auto-meter convention (D-C1b): at the metered EV100 of a uniform scene of
        // luminance L, the physical multiplier maps L to the 0.18 key exactly as
        // Auto does (EV100 = log2(L * 100 / 12.5)).
        for (const float luminance : { 0.01f, 1.0f, 250.0f, 50000.0f }) {
            const float metered = std::log2(luminance * 100.0f / 12.5f);
            CHECK(near(exposureMultiplier(metered) * luminance, 0.18f, 1.0e-5f));
        }
        // Projection: 29 mm on a 24 mm sensor is about 45 degrees vertical, and the
        // FOV/focal-length conversions invert each other.
        const float fov = verticalFovRadians(24.0f, 29.0f);
        CHECK(near(fov * 180.0f / std::numbers::pi_v<float>, 44.9f, 0.1f));
        CHECK(near(focalLengthForVerticalFov(24.0f, fov), 29.0f, 1.0e-4f));
        Iridium::CameraComponent value{};
        value.physicalEnabled = true;
        CHECK(drivesExposure(value) && drivesDepthOfField(value) &&
            drivesMotionBlur(value) && drivesVignette(value));
        value.exposureInfluence = 0.0f;
        CHECK(!drivesExposure(value));
        value.enabled = false;
        CHECK(!drivesDepthOfField(value));
        return true;
    }

    bool multiSelectEditsOnlyChangedFields() {
        const auto fields = Iridium::cameraComponentFields();
        Iridium::CameraComponent before{};
        Iridium::CameraComponent after = before;
        CHECK(Iridium::componentFieldsEqual(fields, &before, &after));
        after.apertureFNumber = 8.0f;
        after.physicalEnabled = true;
        CHECK(!Iridium::componentFieldsEqual(fields, &before, &after));
        // Another selected camera keeps its own focal length and ISO.
        Iridium::CameraComponent other{};
        other.focalLengthMm = 85.0f;
        other.iso = 800.0f;
        Iridium::copyChangedComponentFields(fields, &before, &after, &other);
        CHECK(other.apertureFNumber == 8.0f && other.physicalEnabled);
        CHECK(other.focalLengthMm == 85.0f && other.iso == 800.0f);
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "field table", fieldTableIsConsistent },
        std::pair{ "domains", domainsAreEnforced },
        std::pair{ "round trip and cook", roundTripsAndCooksDeterministically },
        std::pair{ "physical math", physicalMathMatchesReferences },
        std::pair{ "multi-select edits only changed fields", multiSelectEditsOnlyChangedFields },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
