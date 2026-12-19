// M9d D4: light schema 3 (colour mode, temperature, tint).
//   - A version 2 light loads in RGB mode with nothing reported and every value kept.
//   - A version 1 light continues through both migrations.
//   - Version 3 round-trips through source and cooks deterministically, with both
//     colours persisted.
//   - Out-of-range colour settings are rejected by the source reader.
#include "scene/Components.h"
#include "scene/authoring/CoreSceneComponentAdapters.h"
#include "scene/authoring/CookedSceneCompiler.h"
#include "scene/authoring/SourceSceneDocument.h"
#include "scene/authoring/SourceSceneLoadTransaction.h"
#include "scene/runtime/CookedScene.h"

#include <array>
#include <cmath>
#include <iostream>
#include <ranges>
#include <string>
#include <string_view>

namespace {

#define CHECK(value) do { if (!(value)) { std::cerr << "check failed at " \
    << __LINE__ << ": " #value "\n"; return false; } } while (false)

    constexpr std::string_view uuid1 = "019fb7d3-0d40-7000-8000-000000000001";
    constexpr std::string_view uuid2 = "019fb7d3-0d40-7000-8000-000000000002";

    [[nodiscard]] std::string sceneWithEntities(std::string_view entities) {
        return R"json({"format":"iridium.scene","schemaVersion":1,"name":"Light v3","entities":)json" +
            std::string(entities) + "}";
    }

    // One root entity with a light, ordered among its siblings by `order`.
    [[nodiscard]] std::string oneLight(std::string_view uuid, int version,
        std::string_view data, int order = 0) {
        return "{\"uuid\":\"" + std::string(uuid) +
            "\",\"components\":[{\"id\":\"iridium.component.relationship\","
            "\"version\":1,\"data\":{\"parent\":null,\"siblingOrder\":" +
            std::to_string(order) + "}},{\"id\":\"iridium.component.light\","
            "\"version\":" + std::to_string(version) + ",\"data\":" +
            std::string(data) + "}]}";
    }

    template <typename StagedScene>
    [[nodiscard]] const LightComponent& light(
        const StagedScene& staged, std::string_view uuid) {
        const Entity entity = *staged.world->identities().resolve(
            *Iridium::SceneEntityUuid::parse(uuid));
        return staged.world->registry().getComponent<LightComponent>(entity);
    }

    template <typename Result>
    [[nodiscard]] bool reportsOnFailure(const Result& result) {
        if (result) return true;
        for (const auto& diagnostic : result.diagnostics)
            std::cerr << "  " << diagnostic.code << " " << diagnostic.propertyPath
                << ": " << diagnostic.message << '\n';
        return false;
    }

    constexpr std::string_view V2Data = R"json({
        "type":2,"colorLinearRec709":[0.25,0.5,1.0],
        "illuminanceLux":90000.0,"luminousIntensityCandela":1250.0,
        "rangeMeters":32.0,"sourceRadiusMeters":0.15,
        "innerConeDegrees":18.0,"outerConeDegrees":42.0,
        "castsShadows":true,"shadowQuality":3,"priority":17})json";

    bool olderLightsLoadInRgbMode() {
        auto registries = Iridium::createCoreSceneRegistryBundle();
        CHECK(registries);
        const std::string input = sceneWithEntities("[" +
            oneLight(uuid1, 2, V2Data) + "," +
            oneLight(uuid2, 1, R"json({"type":1,"color":[1.0,0.5,0.25],"intensity":250.0})json", 1) +
            "]");
        const auto read = Iridium::readSourceSceneSchema1(
            input, registries.runtime, registries.source);
        CHECK(reportsOnFailure(read));
        // Version 2 to 3 reports nothing: the light is unchanged. (The version 1
        // light still reports its own two adoptions.)
        CHECK(std::ranges::none_of(read.diagnostics, [](const auto& diagnostic) {
            return diagnostic.migrationFrom == 2;
        }));
        CHECK(std::ranges::count_if(read.diagnostics, [](const auto& diagnostic) {
            return diagnostic.migrationFrom == 1;
        }) == 2);

        const auto written = Iridium::writeSourceSceneCanonical(
            *read.document, registries.runtime, registries.source);
        CHECK(written);
        const auto canonical = Iridium::SourceJson::parse(*written.bytes);
        for (size_t index = 0; index < 2; ++index) {
            const auto& component = canonical.at("entities").at(index)
                .at("components").at(1);
            CHECK(component.at("version") == 3);
            CHECK(component.at("data").at("colorMode") == 0);
            CHECK(component.at("data").at("colorTemperatureKelvin") == 6500.0f);
            CHECK(component.at("data").at("colorTintDuv") == 0.0f);
        }

        auto staged = Iridium::stageSourceScene(
            *read.document, registries.runtime, registries.source);
        CHECK(staged);
        const LightComponent& v2 = light(*staged.staging, uuid1);
        CHECK(v2.colorMode == LightColorMode::Rgb);
        CHECK(v2.colorLinearRec709 == glm::vec3(0.25f, 0.5f, 1.0f));
        CHECK(v2.luminousIntensityCandela == 1250.0f);
        CHECK(v2.colorTemperatureKelvin == 6500.0f && v2.colorTintDuv == 0.0f);
        const LightComponent& v1 = light(*staged.staging, uuid2);
        CHECK(v1.colorMode == LightColorMode::Rgb);
        CHECK(v1.colorLinearRec709 == glm::vec3(1.0f, 0.5f, 0.25f));
        CHECK(v1.luminousIntensityCandela == 250.0f);
        return true;
    }

    bool v3RoundTripsAndCooksDeterministically() {
        auto registries = Iridium::createCoreSceneRegistryBundle();
        CHECK(registries);
        const std::string input = sceneWithEntities("[" + oneLight(uuid1, 3, R"json({
            "type":1,"colorLinearRec709":[0.25,0.5,1.0],
            "illuminanceLux":90000.0,"luminousIntensityCandela":1250.0,
            "rangeMeters":32.0,"sourceRadiusMeters":0.15,
            "innerConeDegrees":18.0,"outerConeDegrees":42.0,
            "castsShadows":true,"shadowQuality":3,"priority":17,
            "colorMode":1,"colorTemperatureKelvin":2700.0,"colorTintDuv":-0.004})json") + "]");
        const auto read = Iridium::readSourceSceneSchema1(
            input, registries.runtime, registries.source);
        CHECK(read);
        CHECK(read.diagnostics.empty());
        const auto written = Iridium::writeSourceSceneCanonical(
            *read.document, registries.runtime, registries.source);
        CHECK(written);
        const auto reread = Iridium::readSourceSceneSchema1(
            *written.bytes, registries.runtime, registries.source);
        CHECK(reread);
        const auto rewritten = Iridium::writeSourceSceneCanonical(
            *reread.document, registries.runtime, registries.source);
        CHECK(rewritten && *rewritten.bytes == *written.bytes);

        auto staged = Iridium::stageSourceScene(
            *reread.document, registries.runtime, registries.source);
        CHECK(staged);
        const LightComponent& value = light(*staged.staging, uuid1);
        CHECK(value.colorMode == LightColorMode::Temperature);
        CHECK(value.colorTemperatureKelvin == 2700.0f);
        CHECK(value.colorTintDuv == -0.004f);
        // The RGB colour is kept while the temperature is in use.
        CHECK(value.colorLinearRec709 == glm::vec3(0.25f, 0.5f, 1.0f));

        const Iridium::CookedSceneCompileInput cookInput{
            .sceneAssetGuid = *Iridium::AssetGuid::parse(
                "01890f4c-0d40-7000-8000-000000000001"),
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
        const LightComponent& cooked = light(*loaded.staging, uuid1);
        CHECK(cooked.type == LightType::Point);
        CHECK(cooked.colorMode == LightColorMode::Temperature);
        CHECK(cooked.colorTemperatureKelvin == 2700.0f);
        CHECK(cooked.colorTintDuv == -0.004f);
        CHECK(cooked.colorLinearRec709 == glm::vec3(0.25f, 0.5f, 1.0f));
        CHECK(cooked.luminousIntensityCandela == 1250.0f);
        CHECK(cooked.priority == 17);

        // The colour settings are part of the cooked scene: another temperature
        // is another artifact.
        auto other = *reread.document;
        other.entities.at(0).components.at(1).data["colorTemperatureKelvin"] = 5600.0f;
        auto otherStaged = Iridium::stageSourceScene(
            std::move(other), registries.runtime, registries.source);
        CHECK(otherStaged);
        const auto third = Iridium::compileCookedScene(*otherStaged.staging,
            registries.runtime, registries.source, cookInput);
        CHECK(third);
        CHECK(Iridium::serializeCookedArtifact(*third.artifact).bytes != firstBlob.bytes);
        return true;
    }

    bool invalidColourSettingsAreRejected() {
        auto registries = Iridium::createCoreSceneRegistryBundle();
        CHECK(registries);
        const auto reads = [&](std::string_view data) {
            return static_cast<bool>(Iridium::readSourceSceneSchema1(
                sceneWithEntities("[" + oneLight(uuid1, 3, data) + "]"),
                registries.runtime, registries.source));
        };
        CHECK(reads(R"json({"colorMode":1,"colorTemperatureKelvin":1000,"colorTintDuv":0.05})json"));
        CHECK(reads(R"json({"colorMode":1,"colorTemperatureKelvin":40000,"colorTintDuv":-0.05})json"));
        CHECK(!reads(R"json({"colorMode":2})json"));
        CHECK(!reads(R"json({"colorMode":-1})json"));
        CHECK(!reads(R"json({"colorTemperatureKelvin":999})json"));
        CHECK(!reads(R"json({"colorTemperatureKelvin":40001})json"));
        CHECK(!reads(R"json({"colorTintDuv":0.051})json"));
        // The rule is the same whichever mode is active: a stored value is valid.
        CHECK(!reads(R"json({"colorMode":0,"colorTemperatureKelvin":0})json"));
        return true;
    }

} // namespace

int main() {
    const std::array tests{
        std::pair{ "older lights load in RGB mode", olderLightsLoadInRgbMode },
        std::pair{ "v3 round trip and cook", v3RoundTripsAndCooksDeterministically },
        std::pair{ "invalid colour settings", invalidColourSettingsAreRejected },
    };
    for (const auto& [name, run] : tests) {
        if (!run()) { std::cerr << "[FAIL] " << name << '\n'; return 1; }
        std::cout << "[PASS] " << name << '\n';
    }
    return 0;
}
