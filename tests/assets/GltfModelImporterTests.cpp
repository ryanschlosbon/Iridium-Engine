#include "assets/AssetMetadata.h"
#include "assets/cooker/AssetCooker.h"
#include "assets/cooker/CookReceipt.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/CookedArtifactResolver.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "assets/model/GltfModelImporter.h"
#include "assets/model/GltfImporterInternal.h"
#include "assets/model/AssetModelPreparationService.h"
#include "assets/model/GltfParsedIntermediate.h"
#include "assets/model/ModelProduct.h"
#include "assets/model/ModelRuntimeProduct.h"
#include "assets/model/MaterialPreviewCompileQueue.h"
#include "assets/model/MaterialPreviewPolicy.h"
#include "core/tasks/TaskSystem.h"
#include "utils/Sha256.h"
#include "material/MaterialAuthoringPatch.h"
#include "material/MaterialCompiler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <numeric>
#include <span>
#include <string>
#include <stop_token>
#include <thread>
#include <variant>
#include <future>
#include <vector>

namespace {

    using namespace Iridium;

    // M7.9.1a: tests that edit the parsed intermediate work on an expanded
    // form with per-primitive "vertices" (schema 2 vertex objects) and
    // "indices", packed back into the binary schema 3 container afterwards.
    nlohmann::ordered_json intermediateVector(const float* values, int count) {
        nlohmann::ordered_json array = nlohmann::ordered_json::array();
        for (int index = 0; index < count; ++index) array.push_back(values[index]);
        return array;
    }

    nlohmann::ordered_json expandIntermediate(std::span<const std::byte> bytes) {
        const GltfParsedDocumentView view = decodeGltfParsedDocument(bytes);
        nlohmann::ordered_json document = nlohmann::ordered_json::parse(view.json);
        for (auto& primitive : document.at("primitives")) {
            const auto& values = primitive.at("geometry");
            const GltfGeometryRange range{
                values[0].get<uint64_t>(), values[1].get<uint64_t>(),
                values[2].get<uint64_t>(), values[3].get<uint64_t>() };
            std::vector<GltfWorkingVertex> vertices;
            std::vector<uint32_t> indices;
            readGltfVertices(view.geometry, range, vertices);
            readGltfIndices(view.geometry, range, indices);
            nlohmann::ordered_json vertexJson = nlohmann::ordered_json::array();
            for (const GltfWorkingVertex& vertex : vertices) {
                vertexJson.push_back({
                    { "color", intermediateVector(&vertex.color.x, 4) },
                    { "normal", intermediateVector(&vertex.normal.x, 3) },
                    { "position", intermediateVector(&vertex.pos.x, 3) },
                    { "tangent", intermediateVector(&vertex.tangent.x, 4) },
                    { "texcoord0", intermediateVector(&vertex.uv0.x, 2) },
                    { "texcoord1", intermediateVector(&vertex.uv1.x, 2) },
                });
            }
            primitive.erase("geometry");
            primitive["vertices"] = std::move(vertexJson);
            primitive["indices"] = indices;
        }
        return document;
    }

    std::vector<std::byte> packIntermediate(nlohmann::ordered_json document) {
        GltfGeometryBlockWriter geometry;
        const auto read = [](const nlohmann::ordered_json& value, float* out, int count) {
            for (int index = 0; index < count; ++index) out[index] = value.at(index).get<float>();
        };
        for (auto& primitive : document.at("primitives")) {
            std::vector<GltfWorkingVertex> vertices;
            for (const auto& vertex : primitive.at("vertices")) {
                GltfWorkingVertex& out = vertices.emplace_back();
                read(vertex.at("color"), &out.color.x, 4);
                read(vertex.at("normal"), &out.normal.x, 3);
                read(vertex.at("position"), &out.pos.x, 3);
                read(vertex.at("tangent"), &out.tangent.x, 4);
                read(vertex.at("texcoord0"), &out.uv0.x, 2);
                read(vertex.at("texcoord1"), &out.uv1.x, 2);
            }
            const std::vector<uint32_t> indices =
                primitive.at("indices").get<std::vector<uint32_t>>();
            const GltfGeometryRange range = geometry.append(vertices, indices);
            primitive.erase("vertices");
            primitive.erase("indices");
            primitive["geometry"] = nlohmann::ordered_json::array({
                range.vertexOffset, range.vertexCount, range.indexOffset, range.indexCount });
        }
        return encodeGltfParsedDocument(document.at("schema").get<uint32_t>(),
            document.dump(), geometry.bytes());
    }

    // M7R R5b.2: the DDC and the preview compiler run on the engine task
    // system (created in main; one exists at a time).
    Iridium::Tasks::TaskSystem* testTasks = nullptr;

    #define CHECK(condition)                                                        \
        do {                                                                        \
            if (!(condition)) {                                                      \
                std::cerr << __FILE__ << ':' << __LINE__                             \
                          << ": CHECK failed: " #condition << '\n';                  \
                return false;                                                        \
            }                                                                        \
        } while (false)

    std::filesystem::path fixtureRoot() {
        return std::filesystem::path(PROJECT_ROOT_DIR) / "tests" / "assets";
    }

    struct TemporaryDirectory {
        std::filesystem::path path =
            std::filesystem::temp_directory_path() /
            ("iridium-gltf-metadata-" +
                std::to_string(
                    std::chrono::steady_clock::now()
                        .time_since_epoch().count()));

        TemporaryDirectory() {
            std::filesystem::create_directories(
                path);
        }

        ~TemporaryDirectory() {
            std::error_code error;
            std::filesystem::remove_all(
                path, error);
        }
    };

    std::vector<std::byte> readFile(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input) return {};
        const std::streamsize size = input.tellg();
        input.seekg(0, std::ios::beg);
        std::vector<std::byte> result(static_cast<size_t>(size));
        if (size != 0) {
            input.read(reinterpret_cast<char*>(result.data()), size);
        }
        return result;
    }

    const CookSection* findSection(const CookedArtifact& artifact, uint32_t id) {
        const auto found = std::ranges::find_if(artifact.sections,
            [id](const CookSection& section) { return section.id == id; });
        return found == artifact.sections.end() ? nullptr : &*found;
    }

    std::optional<CookedModelProductData> decodeModel(
        const CookedArtifact& artifact,
        std::vector<CookDiagnostic>& diagnostics) {
        CookedModelReadResult decoded = readCookedModelProduct(artifact);
        diagnostics.insert(diagnostics.end(), decoded.diagnostics.begin(),
            decoded.diagnostics.end());
        return std::move(decoded.data);
    }

    std::optional<PreparedAssetCook> preparedFixture() {
        const auto metadata = readAssetMetadata(
            fixtureRoot() / "gltf_model_cooker_fixture.gltf.iridium.meta");
        if (!metadata.metadata) return std::nullopt;
        ImporterRegistry registry;
        registry.registerImporter(std::make_shared<GltfModelImporter>());
        return prepareAssetCook(registry, fixtureRoot(),
            "gltf_model_cooker_fixture.gltf", *metadata.metadata, {
                .platform = "windows-x64",
                .profile = "release",
                .qualityPolicy = "reference",
            }, "m3.4-model-v1");
    }

    bool testLivePolicyPrecedenceAndTopologyPreservation() {
        const auto material = createAssetGuidV7();
        const auto primitive = createAssetGuidV7();
        const auto piece = createAssetGuidV7();
        CookedModelProductData product;
        product.materials.push_back({.materialGuid = material});
        CookedModelPrimitive part;
        part.sourcePrimitiveGuid = primitive;
        part.primitiveGuid = piece;
        part.materialGuid = material;
        part.transparency.requestedClass = TransparencyClass::LayeredGlass;
        part.transparency.resolvedClass = TransparencyClass::ThinGlass;
        part.transparency.flags = CompiledTransparencyFallbackApplied | CompiledTransparencyTopologyRequired;
        product.manifest.primitives.push_back(part);
        SourceMaterial source;
        source.transparencyPolicy.requestedClass = TransparencyClass::LayeredGlass;
        const std::map<AssetGuid, SourceMaterial> sources{{material, source}};
        nlohmann::json settings{{"transparency_policies", {
            {material.toString(), {{"class", "layered_glass"}, {"quality", "hero4"}, {"priority", 4}, {"thin_sheet_thickness_m", .03}}},
            {primitive.toString(), {{"class", "layered_glass"}, {"quality", "cinematic8"}, {"priority", 9}, {"thin_sheet_thickness_m", .06}}}
        }}};
        const auto policies = applyPreviewPolicySettings(product, sources, settings);
        CHECK(policies.at(piece).priority == 9);
        CHECK(policies.at(piece).quality == TransparencyQuality::Cinematic8);
        CHECK(policies.at(piece).thinSheetThicknessMeters == .06f);
        CHECK(policies.at(piece).resolvedClass == TransparencyClass::ThinGlass);
        CHECK(policies.at(piece).flags == part.transparency.flags);
        settings["transparency_policies"].erase(primitive.toString());
        const auto inherited = applyPreviewPolicySettings(product, sources, settings);
        CHECK(inherited.at(piece).priority == 4);
        CHECK(inherited.at(piece).quality == TransparencyQuality::Hero4);
        settings["transparency_policies"][material.toString()]["class"] = "thin_glass";
        bool rejected = false;
        try { (void)applyPreviewPolicySettings(product, sources, settings); }
        catch (const std::runtime_error&) { rejected = true; }
        CHECK(rejected);
        return true;
    }

    bool testBoundedAsyncMaterialPreviewCompiler() {
        // M7R R5b.2: the compile is a Normal task on the engine task system.
        MaterialPreviewCompileQueue queue;
        queue.setTaskSystem(testTasks);
        std::promise<void> release;
        const auto gate = release.get_future().share();
        const auto caller = std::this_thread::get_id();
        std::thread::id worker;
        const bool accepted = queue.submit(17, [&worker, gate] {
            worker = std::this_thread::get_id();
            gate.wait();
            return RuntimeCanonicalMaterialResult{};
        });
        const bool busy = queue.busy();
        const bool prematureCompletion = queue.poll().has_value();
        const bool secondAccepted = queue.submit(18, [] { return RuntimeCanonicalMaterialResult{}; });
        // Release before any assertion so a failed assertion cannot block shutdown.
        release.set_value();
        CHECK(accepted && busy && !prematureCompletion && !secondAccepted);
        auto waitForCompletion = [&]() {
            std::optional<MaterialPreviewCompileQueue::Completion> result;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!(result = queue.poll()) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return result;
        };
        const auto completed = waitForCompletion();
        CHECK(completed && completed->serial == 17 && completed->diagnostic.empty());
        CHECK(worker != caller);
        CHECK(!queue.busy());
        CHECK(queue.submit(19, []() -> RuntimeCanonicalMaterialResult {
            throw std::runtime_error("test invalid material");
        }));
        const auto failed = waitForCompletion();
        CHECK(failed && failed->serial == 19 && failed->diagnostic == "test invalid material");
        CHECK(queue.submit(20, [] { return RuntimeCanonicalMaterialResult{}; }));
        const auto recovered = waitForCompletion();
        CHECK(recovered && recovered->serial == 20 && recovered->diagnostic.empty());
        return true;
    }

    bool testMaterialEditsSurviveSourceChanges() {
        using Json = nlohmann::json;
        const Json patch{{"schema_version", 1}, {"values", {
            {"/pbrMetallicRoughness/metallicFactor", 0.0},
            {"/extensions/KHR_materials_transmission/transmissionFactor", 1.0}}}};
        Json source{{"pbrMetallicRoughness", {{"metallicFactor", 1.0}, {"roughnessFactor", .2}}}};
        applyMaterialAuthoringPatch(source, patch);
        CHECK(source["pbrMetallicRoughness"]["metallicFactor"] == 0.0);
        CHECK(source["pbrMetallicRoughness"]["roughnessFactor"] == .2);
        Json reimported{{"pbrMetallicRoughness", {{"metallicFactor", .9}, {"roughnessFactor", .7}}}};
        applyMaterialAuthoringPatch(reimported, patch);
        CHECK(reimported["pbrMetallicRoughness"]["metallicFactor"] == 0.0);
        CHECK(reimported["pbrMetallicRoughness"]["roughnessFactor"] == .7);
        const auto document = importGltfSourceMaterialsJson(Json{
            {"asset", {{"version", "2.0"}}}, {"materials", Json::array({reimported})}}.dump());
        CHECK(!document.hasErrors());
        CHECK(compileSourceMaterialDocument(document).succeeded());
        // The private runtime preview and durable reimport use the same source
        // semantics, including extension merges rather than packed-color edits.
        const auto baseline = importGltfSourceMaterialsJson(Json{
            {"asset", {{"version", "2.0"}}}, {"materials", Json::array({{
                {"pbrMetallicRoughness", {{"metallicFactor", .8}, {"roughnessFactor", .3}}},
                {"extensions", {{"KHR_materials_clearcoat", {{"clearcoatFactor", .5}, {"clearcoatRoughnessFactor", .7}}}}}
            }})}}.dump());
        CHECK(!baseline.hasErrors());
        Json previewPatch{{"schema_version", 1}, {"values", {
            {"/pbrMetallicRoughness/metallicFactor", .1},
            {"/extensions/KHR_materials_clearcoat/clearcoatFactor", .9},
            {"/extensions/KHR_materials_emissive_strength/emissiveStrength", 4.0}}}};
        const auto previewSource = withMaterialAuthoringPatch(baseline.materials().front(), previewPatch);
        CHECK(previewSource.metallicRoughness.metallicFactor.value == .1f);
        CHECK(previewSource.metallicRoughness.roughnessFactor.value == .3f);
        CHECK(previewSource.emissiveStrength.value == 4.0f);
        CHECK(baseline.materials().front().metallicRoughness.metallicFactor.value == .8f);
        const auto previewValues = materialAuthoringSourceValues(previewSource);
        CHECK(previewValues.at("/extensions/KHR_materials_clearcoat/clearcoatRoughnessFactor") == .7);
        CHECK(previewValues.at("/extensions/KHR_materials_clearcoat/clearcoatFactor") == .9);
        CHECK(compileSourceMaterial(previewSource).succeeded());
        auto textured = baseline.materials().front();
        textured.textures.push_back({.semantic = SourceTextureSemantic::Normal, .textureIndex = 7,
            .imageIdentity = "preserved-normal.png"});
        const auto texturedPreview = withMaterialAuthoringPatch(textured, Json{
            {"schema_version", 1}, {"values", {{"/normalTexture/scale", .25}}}});
        CHECK(texturedPreview.textures.front().textureIndex == 7);
        CHECK(texturedPreview.textures.front().imageIdentity == "preserved-normal.png");
        CHECK(texturedPreview.textures.front().scalar.value == .25f);
        CHECK(texturedPreview.normalScale.value == .25f);

        auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        const auto identity = std::ranges::find_if(prepared->context.subassets,
            [](const auto& asset) { return asset.sourceKey == "materials/0"; });
        CHECK(identity != prepared->context.subassets.end());
        const std::string guid = identity->guid.toString();
        auto settings = prepared->importer->normalizeSettings(2,
            {{"material_overrides", {{guid, patch}}}}, true);
        CHECK(settings.valid());
        const auto product = prepared->importer->cook(prepared->source, settings,
            prepared->target, prepared->context);
        CHECK(!hasCookErrors(product.diagnostics));
        const auto section = std::ranges::find_if(product.sections,
            [](const auto& value) { return value.id == kCookedModelMaterialSection; });
        CHECK(section != product.sections.end());
        std::vector<CookDiagnostic> diagnostics;
        const auto materials = readModelMaterials(section->bytes, diagnostics);
        CHECK(materials && diagnostics.empty());
        const auto material = std::ranges::find_if(*materials,
            [&](const auto& value) { return value.materialGuid == identity->guid; });
        CHECK(material != materials->end());
        CHECK(material->compiled.standard.metallicFactor == 0.0f);
        CHECK(material->compiled.transparency.resolvedClass == TransparencyClass::ThinGlass);
        Json invalidPatch = patch;
        invalidPatch["values"]["/pbrMetallicRoughness/metallicFactor"] = -1;
        CHECK(!prepared->importer->normalizeSettings(2,
            {{"material_overrides", {{guid, invalidPatch}}}}, true).valid());
        // M9d: an edit whose values are each in range but which does not compile (a
        // volume with transmission turned off) must fail the cook with that
        // material's error, not return an empty product without one.
        Json failingPatch = patch;
        failingPatch["values"]["/extensions/KHR_materials_transmission/transmissionFactor"] = 0.0;
        failingPatch["values"]["/extensions/KHR_materials_volume/thicknessFactor"] = 1.0;
        auto failingSettings = prepared->importer->normalizeSettings(2,
            {{"material_overrides", {{guid, failingPatch}}}}, true);
        CHECK(failingSettings.valid());
        const auto failedProduct = prepared->importer->cook(prepared->source, failingSettings,
            prepared->target, prepared->context);
        CHECK(hasCookErrors(failedProduct.diagnostics));
        CHECK(std::ranges::any_of(failedProduct.diagnostics, [](const CookDiagnostic& value) {
            return value.code == "MATERIAL_VOLUME_WITHOUT_TRANSMISSION"; }));
        return true;
    }

    // M7.9.2f (C2): normal-variance roughness. Material 0 gains a normal map
    // (a generated roughness view), material 1 a normal map and a
    // metallic-roughness texture on the same UVs (a paired view).
    bool testSpecularAntialiasingPairsAndGeneratesRoughness() {
        using Json = nlohmann::json;
        TemporaryDirectory directory;
        const std::vector<std::byte> fixtureBytes = readFile(fixtureRoot() /
            "gltf_model_cooker_fixture.gltf");
        Json gltf = Json::parse(std::string(
            reinterpret_cast<const char*>(fixtureBytes.data()), fixtureBytes.size()));
        // An 8x8 checkerboard of normals tilted +/-0.4 rad, so the views
        // have mips whose roughness the variance raises.
        gltf["images"][0]["uri"] = "data:image/png;base64,"
            "iVBORw0KGgoAAAANSUhEUgAAAAgAAAAICAIAAABLbSncAAAAIElEQVR42mPc2PB1LgNDMgMD"
            "GsmEVTSZgYEJq+hA6wAABAUh03P/HQ4AAAAASUVORK5CYII=";
        gltf["materials"][0]["normalTexture"] = { { "index", 0 }, { "scale", 0.5 } };
        gltf["materials"][1]["normalTexture"] = { { "index", 0 } };
        gltf["materials"][1]["pbrMetallicRoughness"]["metallicRoughnessTexture"] =
            { { "index", 0 } };
        {
            std::ofstream output(directory.path / "fixture.gltf", std::ios::binary);
            output << gltf.dump();
        }
        const auto metadata = readAssetMetadata(
            fixtureRoot() / "gltf_model_cooker_fixture.gltf.iridium.meta");
        CHECK(metadata.metadata);
        ImporterRegistry registry;
        registry.registerImporter(std::make_shared<GltfModelImporter>());
        const auto prepared = prepareAssetCook(registry, directory.path,
            "fixture.gltf", *metadata.metadata, {
                .platform = "windows-x64",
                .profile = "release",
                .qualityPolicy = "reference",
            }, "m3.4-model-v1");
        CHECK(prepared.valid());
        const auto guidOf = [&](std::string_view key) {
            const auto found = std::ranges::find_if(prepared.context.subassets,
                [key](const auto& asset) { return asset.sourceKey == key; });
            return found == prepared.context.subassets.end()
                ? AssetGuid{} : found->guid;
        };
        const AssetGuid generatedGuid = guidOf("materials/0");
        const AssetGuid pairedGuid = guidOf("materials/1");
        CHECK(!generatedGuid.isNil() && !pairedGuid.isNil());

        const auto cookWith = [&](const Json& values) {
            const NormalizedImportSettings settings =
                prepared.importer->normalizeSettings(2, values, true);
            std::optional<CookedModelProductData> data;
            if (!settings.valid()) return data;
            const CookProduct product = prepared.importer->cook(prepared.source,
                settings, prepared.target, prepared.context);
            if (hasCookErrors(product.diagnostics)) {
                for (const CookDiagnostic& diagnostic : product.diagnostics) {
                    std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
                }
                return data;
            }
            const CookedArtifactBlob blob = serializeCookedArtifact({
                .assetGuid = prepared.assetGuid,
                .artifactType = product.artifactType,
                .artifactSchemaVersion = product.artifactSchemaVersion,
                .target = prepared.target,
                .cookKey = std::string(64, 'c'),
                .sections = product.sections,
            });
            const CookedArtifactReadResult artifact =
                readCookedArtifact(blob.bytes, blob.artifactHash);
            if (!artifact.valid()) return data;
            std::vector<CookDiagnostic> diagnostics;
            data = decodeModel(*artifact.artifact, diagnostics);
            if (hasCookErrors(diagnostics)) data.reset();
            return data;
        };
        const auto material = [](const CookedModelProductData& data,
            const AssetGuid& guid) -> const CookedModelMaterial* {
            const auto found = std::ranges::find_if(data.materials,
                [&guid](const auto& value) { return value.materialGuid == guid; });
            if (found == data.materials.end()) {
                std::cerr << "  material " << guid.toString() << " missing" << std::endl;
                std::abort();
            }
            return &*found;
        };
        const auto roughnessView = [](const CookedModelProductData& data,
            const CookedModelMaterial& material) -> const CookedModelTextureView* {
            for (const CookedModelTextureBinding& binding : material.textureBindings) {
                if (material.compiled.textureOperations[binding.operationIndex].semantic ==
                    SourceTextureSemantic::MetallicRoughness) {
                    return &data.textureViews[binding.textureViewIndex];
                }
            }
            return nullptr;
        };
        constexpr uint32_t mrBit =
            1u << static_cast<uint32_t>(SourceTextureSemantic::MetallicRoughness);

        // Default: off; every material stays as authored.
        const auto standard = cookWith(Json::object());
        CHECK(standard);
        CHECK(standard->textureViews.size() == 3);
        CHECK(material(*standard, generatedGuid)->compiled.standard.roughnessFactor == 0.4f);
        CHECK(material(*standard, generatedGuid)->compiled.textureOperations.size() == 2);

        // Enabled for the model at strength one.
        const Json enabledSettings = { { "specular_antialiasing", { { "enabled", true } } } };
        const auto enabled = cookWith(enabledSettings);
        CHECK(enabled);
        const CookedModelMaterial* generated = material(*enabled, generatedGuid);
        const CookedModelMaterial* paired = material(*enabled, pairedGuid);
        CHECK(generated->compiled.standard.roughnessFactor == 1.0f);
        CHECK((generated->compiled.standard.textureMask & mrBit) != 0);
        CHECK(generated->compiled.textureOperations.size() == 3);
        CHECK(paired->compiled.standard.roughnessFactor == 1.0f);
        CHECK(paired->compiled.textureOperations.size() == 2);
        const CookedModelTextureView* generatedView = roughnessView(*enabled, *generated);
        const CookedModelTextureView* pairedView = roughnessView(*enabled, *paired);
        CHECK(generatedView && pairedView && generatedView != pairedView);
        CHECK(generatedView->manifest.semantic == TextureSemantic::Data);
        CHECK(generatedView->manifest.mips.size() > 1);
        // Color, normal (shared by both materials), generated and paired.
        CHECK(enabled->textureViews.size() == 4);

        // Per-material opt-out keeps that material as authored.
        const auto optedOut = cookWith({ { "specular_antialiasing", { { "enabled", true },
            { "materials", { { generatedGuid.toString(), { { "enabled", false } } } } } } } });
        CHECK(optedOut);
        CHECK(material(*optedOut, generatedGuid)->compiled.standard.roughnessFactor ==
            0.4f);
        CHECK(material(*optedOut, generatedGuid)->compiled.textureOperations.size() == 2);
        CHECK(material(*optedOut, pairedGuid)->compiled.standard.roughnessFactor == 1.0f);

        // Per-material opt-in with the model off changes only that material.
        const auto optedIn = cookWith({ { "specular_antialiasing", {
            { "materials", { { pairedGuid.toString(), { { "enabled", true } } } } } } } });
        CHECK(optedIn);
        CHECK(optedIn->textureViews.size() == 3);
        CHECK(material(*optedIn, generatedGuid)->compiled.standard.roughnessFactor == 0.4f);
        CHECK(material(*optedIn, pairedGuid)->compiled.standard.roughnessFactor == 1.0f);
        CHECK(roughnessView(*optedIn, *material(*optedIn, pairedGuid))->payload ==
            pairedView->payload);

        // Strength without enabling stays off; the strength changes views.
        const auto strengthOnly = cookWith({ { "specular_antialiasing",
            { { "strength", 2.0 } } } });
        CHECK(strengthOnly);
        CHECK(strengthOnly->textureViews.size() == 3);
        const auto stronger = cookWith({ { "specular_antialiasing",
            { { "enabled", true }, { "strength", 2.0 } } } });
        CHECK(stronger);
        CHECK(roughnessView(*stronger, *material(*stronger, pairedGuid))->payload !=
            pairedView->payload);

        // Distinct recipes that cook to the same view share it: material 1
        // generates from the mirrored normal scale, which has the same spread.
        {
            gltf["materials"][1]["normalTexture"]["scale"] = -0.5;
            gltf["materials"][1]["pbrMetallicRoughness"].erase("metallicRoughnessTexture");
            gltf["materials"][1]["pbrMetallicRoughness"]["roughnessFactor"] = 0.4;
            {
                std::ofstream output(directory.path / "mirrored.gltf", std::ios::binary);
                output << gltf.dump();
            }
            const auto mirrored = prepareAssetCook(registry, directory.path,
                "mirrored.gltf", *metadata.metadata, prepared.target, "m3.4-model-v1");
            CHECK(mirrored.valid());
            const NormalizedImportSettings mirroredSettings =
                mirrored.importer->normalizeSettings(2, enabledSettings, true);
            CHECK(mirroredSettings.valid());
            const CookProduct product = mirrored.importer->cook(mirrored.source,
                mirroredSettings, mirrored.target, mirrored.context);
            CHECK(!hasCookErrors(product.diagnostics));
            const auto section = std::ranges::find_if(product.sections,
                [](const auto& value) { return value.id == kCookedModelMaterialSection; });
            CHECK(section != product.sections.end());
            std::vector<CookDiagnostic> diagnostics;
            const auto materials = readModelMaterials(section->bytes, diagnostics);
            CHECK(materials && materials->size() == 2);
            const auto roughnessViewIndex = [](const CookedModelMaterial& value) {
                for (const CookedModelTextureBinding& binding : value.textureBindings) {
                    if (value.compiled.textureOperations[binding.operationIndex].semantic ==
                        SourceTextureSemantic::MetallicRoughness) {
                        return static_cast<int64_t>(binding.textureViewIndex);
                    }
                }
                return int64_t{ -1 };
            };
            CHECK(roughnessViewIndex((*materials)[0]) >= 0);
            CHECK(roughnessViewIndex((*materials)[0]) == roughnessViewIndex((*materials)[1]));
        }

        // Out-of-range values warn and fall back.
        const NormalizedImportSettings outOfRange =
            prepared.importer->normalizeSettings(2, { { "specular_antialiasing",
                { { "strength", 9.0 } } } }, true);
        CHECK(outOfRange.valid());
        CHECK(std::ranges::any_of(outOfRange.diagnostics, [](const auto& diagnostic) {
            return diagnostic.code == "GLTF_SPECULAR_AA_FIELD";
        }));
        return true;
    }

    // A base lobe whose roughness map uses other UVs keeps its roughness; a
    // clearcoat normal without a clearcoat roughness map generates one.
    bool testSpecularAntialiasingPlanSkipsMismatchedUvs() {
        using Json = nlohmann::json;
        const auto document = importGltfSourceMaterialsJson(Json{
            { "asset", { { "version", "2.0" } } },
            { "extensionsUsed", { "KHR_materials_clearcoat" } },
            { "images", { { { "uri", "normal.png" } }, { { "uri", "orm.png" } } } },
            { "textures", { { { "source", 0 } }, { { "source", 1 } } } },
            { "materials", { {
                { "pbrMetallicRoughness", { { "roughnessFactor", 0.3 },
                    { "metallicRoughnessTexture", { { "index", 1 }, { "texCoord", 1 } } } } },
                { "normalTexture", { { "index", 0 } } },
                { "extensions", { { "KHR_materials_clearcoat", {
                    { "clearcoatFactor", 1.0 }, { "clearcoatRoughnessFactor", 0.2 },
                    { "clearcoatNormalTexture", { { "index", 0 }, { "scale", 0.7 } } } } } } },
            } } },
        }.dump());
        CHECK(!document.hasErrors());
        const MaterialCompileResult compiled =
            compileSourceMaterial(document.materials().front());
        CHECK(compiled.succeeded());
        CompiledMaterial material = *compiled.material;
        std::vector<CookDiagnostic> diagnostics;
        const std::vector<gltf_import::RoughnessVarianceUse> uses =
            gltf_import::planRoughnessVariance(material, 1.5f, "materials/0", diagnostics);
        CHECK(uses.size() == 1);
        CHECK(uses[0].generated);
        CHECK(uses[0].normalImageIndex == 0);
        CHECK(uses[0].roughnessFactor == std::round(0.2f * 255.0f) / 255.0f);
        CHECK(uses[0].normalScale == 0.7f);
        CHECK(uses[0].strength == 1.5f);
        const CompiledTextureOperation& generated =
            material.textureOperations[uses[0].operationIndex];
        CHECK(generated.semantic == SourceTextureSemantic::ClearcoatRoughness);
        CHECK(generated.sourceImageIndex == 0u);
        CHECK(std::ranges::is_sorted(material.textureOperations, {},
            [](const CompiledTextureOperation& operation) {
                return static_cast<uint32_t>(operation.semantic);
            }));
        CHECK(material.standard.roughnessFactor == 0.3f);
        const ClearcoatLobe* clearcoat = nullptr;
        for (const ComplexLobeRecord& record : material.complexLobes) {
            if (const auto* lobe = std::get_if<ClearcoatLobe>(&record.data)) clearcoat = lobe;
        }
        CHECK(clearcoat && clearcoat->roughnessFactor == 1.0f);
        CHECK(material.contentHash == calculateCompiledMaterialHash(material));
        CHECK(material.contentHash != compiled.material->contentHash);
        CHECK(std::ranges::any_of(diagnostics, [](const CookDiagnostic& diagnostic) {
            return diagnostic.code == "GLTF_SPECULAR_AA_UV_MISMATCH";
        }));
        // Strength zero changes nothing.
        CompiledMaterial untouched = *compiled.material;
        CHECK(gltf_import::planRoughnessVariance(untouched, 0.0f, "m", diagnostics).empty());
        CHECK(untouched.contentHash == compiled.material->contentHash);
        return true;
    }

    bool testExplicitVersion7Compatibility() {
        auto metadata = readAssetMetadata(
            fixtureRoot() / "gltf_model_cooker_fixture.gltf.iridium.meta");
        CHECK(metadata.metadata);
        metadata.metadata->importerVersion = kPreviousGltfModelImporterVersion;
        ImporterRegistry registry;
        registerGltfModelImporters(registry);
        const auto legacy = registry.selectExplicit("iridium.gltf-model", 7);
        CHECK(legacy.valid());
        CHECK(!registry.selectExplicit("iridium.gltf-model", 6).valid());
        const auto bytes = readFile(fixtureRoot() / "gltf_model_cooker_fixture.gltf");
        const auto automatic = registry.selectAutomatic(
            "gltf_model_cooker_fixture.gltf", bytes);
        CHECK(automatic.valid());
        CHECK(automatic.importer->descriptor().implementationVersion == 8);
        const auto settings = legacy.importer->normalizeSettings(
            2, nlohmann::json::object(), true);
        CHECK(settings.valid());
        CHECK(!settings.values.contains("generate_lods"));
        CHECK(!legacy.importer->normalizeSettings(2,
            {{ "generate_lods", true }}, true).valid());
        CHECK(!legacy.importer->normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_allow_boundary_collapse", true },
        }, true).valid());
        CHECK(!legacy.importer->normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_split_boundary_fans", true },
        }, true).valid());
        CHECK(!legacy.importer->normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_transactional_orientation", true },
        }, true).valid());
        CHECK(!legacy.importer->normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_transactional_topology", true },
        }, true).valid());

        const auto prepared = prepareAssetCook(registry, fixtureRoot(),
            "gltf_model_cooker_fixture.gltf", *metadata.metadata, {
                .platform = "windows-x64", .profile = "release",
                .qualityPolicy = "reference",
            }, "m3.4-model-v1");
        CHECK(prepared.valid());
        const auto blob = buildPreparedArtifact(prepared);
        const auto artifact = readCookedArtifact(blob.bytes, blob.artifactHash);
        CHECK(artifact.valid());
        CHECK(artifact.artifact->artifactSchemaVersion == 6);
        const auto model = readCookedModelProduct(*artifact.artifact);
        CHECK(model.valid());
        CHECK(model.data->lodChains.empty());
        CHECK(makeRuntimeModelCpuData(*model.data).valid());

        const auto currentPrepared = preparedFixture();
        CHECK(currentPrepared && currentPrepared->valid());
        CHECK(currentPrepared->cookKey != prepared.cookKey);
        const auto currentBlob = buildPreparedArtifact(*currentPrepared);
        const auto current = readCookedArtifact(currentBlob.bytes);
        CHECK(current.valid());
        CHECK(current.artifact->artifactSchemaVersion == 7);
        CHECK(current.artifact->sections.size() == artifact.artifact->sections.size());
        for (const CookSection& section : artifact.artifact->sections) {
            const CookSection* candidate = findSection(*current.artifact, section.id);
            CHECK(candidate);
            if (section.id == kCookedModelManifestSection) {
                std::vector<CookDiagnostic> diagnostics;
                auto manifest = readModelManifest(section.bytes, diagnostics);
                CHECK(manifest);
                manifest->schemaVersion = kCookedModelSchemaVersion;
                CHECK(serializeModelManifest(*manifest) == candidate->bytes);
            }
            else {
                CHECK(section.bytes == candidate->bytes);
                CHECK(section.schemaVersion == candidate->schemaVersion);
            }
        }
        return true;
    }

    bool testDeterministicCookAndArtifactRoundTrip() {
        const auto prepared = preparedFixture();
        CHECK(prepared.has_value());
        if (!prepared->valid()) {
            for (const CookDiagnostic& diagnostic : prepared->diagnostics) {
                std::cerr << diagnostic.code << ": "
                          << diagnostic.message << '\n';
            }
        }
        CHECK(prepared->valid());
        // fastgltf, DirectXTex, bc7e (M7.9.2c) and the texture processing
        // revision (M7.9.2e).
        CHECK(prepared->resolvedDependencies.size() == 4);
        CHECK(std::ranges::all_of(
            prepared->resolvedDependencies,
            [](const AssetDependency& dependency) {
                return dependency.type ==
                    AssetDependencyType::Tool;
            }));
        CHECK(prepared->source.discoveredSubassets.size() == 7);
        CHECK(std::ranges::all_of(
            prepared->source.subassetPayloads,
            [](const ParsedSourceAsset::
                SubassetPayload& payload) {
                return !payload.bytes.empty() &&
                    payload.parsedBytes.empty();
            }));
        const auto subassetMatches = matchSubassets(
            prepared->context.subassets,
            prepared->source.discoveredSubassets);
        CHECK(subassetMatches.size() == 7);
        CHECK(std::ranges::all_of(subassetMatches,
            [](const SubassetMatch& match) {
                return match.method ==
                    SubassetMatchMethod::ExactSourceKey &&
                    match.existingGuid.has_value();
            }));
        const auto imageIdentity = std::ranges::find_if(
            prepared->source.discoveredSubassets,
            [](const DiscoveredSubasset& subasset) {
                return subasset.sourceKey == "images/0";
            });
        CHECK(imageIdentity !=
            prepared->source.discoveredSubassets.end());
        CHECK(imageIdentity->assetType == "iridium.texture");
        CHECK(imageIdentity->structuralFingerprint ==
            "431ced6916a2a21a156e38701afe55bbd7f88969fbbfc56d7fe099d47f265460");

        const CookedArtifactBlob first = buildPreparedArtifact(*prepared);
        const CookedArtifactBlob second = buildPreparedArtifact(*prepared);
        CHECK(first.bytes == second.bytes);
        CHECK(first.artifactHash == second.artifactHash);

        const CookedArtifactReadResult artifact =
            readCookedArtifact(first.bytes, first.artifactHash);
        CHECK(artifact.valid());
        CHECK(artifact.artifact->artifactType == "iridium.model");
        CHECK(artifact.artifact->assetGuid == prepared->assetGuid);

        const CookedModelReadResult typed =
            readCookedModelProduct(*artifact.artifact);
        CHECK(typed.valid());
        const RuntimeModelCpuResult runtime =
            makeRuntimeModelCpuData(*typed.data);
        CHECK(runtime.valid());
        CHECK(runtime.data->vertices.size() == 12);
        CHECK(runtime.data->indices.size() == 12);
        CHECK(runtime.data->geometryArena.abiVersion ==
            GeometryArenaAbiVersion);
        CHECK(runtime.data->geometryArena.uint16Indices.size() == 12);
        CHECK(runtime.data->geometryArena.uint32Indices.empty());
        CHECK(runtime.data->geometryArena.stats.sourceIndexBytes == 48);
        CHECK(runtime.data->geometryArena.stats.arenaIndexBytes == 24);
        CHECK(runtime.data->primitives.size() == 4);
        CHECK(typed.data->materials.size() == 2);
        CHECK(typed.data->materials[0].sourceKey ==
            "materials/0");
        CHECK(typed.data->materials[0]
            .compiled.textureOperations.size() == 1);
        CHECK(typed.data->materials[0]
            .textureBindings.size() == 1);
        CHECK(typed.data->materials[0]
            .textureBindings[0].operationIndex == 0);
        CHECK(typed.data->materials[0]
            .textureBindings[0].sourceImageIndex == 0);
        CHECK(typed.data->materials[0]
            .textureBindings[0].textureViewIndex == 0);
        CHECK(typed.data->materials[0]
            .textureBindings[0].textureGuid ==
            AssetGuid::parse(
                "019f9bce-85b8-7120-890a-0b0c0d0e0f10")
                .value());
        CHECK(typed.data->materials[1]
            .textureBindings.empty());
        CHECK(typed.data->textureViews.size() == 1);
        CHECK(typed.data->textureViews[0].textureGuid ==
            typed.data->materials[0]
                .textureBindings[0].textureGuid);
        CHECK(typed.data->textureViews[0]
            .manifest.semantic == TextureSemantic::Color);
        CHECK(typed.data->textureViews[0]
            .manifest.viewColorSpace ==
            TextureViewColorSpace::sRGB);
        const RuntimeMaterialFallbacks fallbacks{
            .white = {
                TextureHandle::fromParts(1, 1),
                SamplerHandle::fromParts(1, 1),
            },
            .normal = {
                TextureHandle::fromParts(2, 1),
                SamplerHandle::fromParts(2, 1),
            },
            .linearData = {
                TextureHandle::fromParts(3, 1),
                SamplerHandle::fromParts(3, 1),
            },
        };
        const std::vector<RuntimeTextureViewBinding>
            textureViews{
                {
                    .materialGuid =
                        typed.data->materials[0].materialGuid,
                    .operationIndex = 0,
                    .textureGuid = typed.data->materials[0]
                        .textureBindings[0].textureGuid,
                    .binding = {
                        TextureHandle::fromParts(10, 2),
                        SamplerHandle::fromParts(11, 3),
                    },
                },
            };
        const RuntimeCanonicalMaterialResult
            runtimeMaterials =
                makeRuntimeCanonicalMaterials(
                    *typed.data, textureViews, fallbacks);
        CHECK(runtimeMaterials.valid());
        CHECK(runtimeMaterials.materials.size() == 2);
        CHECK(runtimeMaterials.materials[0]
            .asset.packed.textureIndices[
                static_cast<uint32_t>(
                    SourceTextureSemantic::BaseColor)] == 10);
        CHECK(runtimeMaterials.materials[0]
            .asset.pipelineState.renderPass ==
            RenderPassClass::GBuffer);
        CHECK(runtimeMaterials.materials[0]
            .asset.pipelineState.depthWrite);
        CHECK(runtimeMaterials.materials[1]
            .asset.pipelineState.renderPass ==
            RenderPassClass::Forward);
        CHECK(runtimeMaterials.materials[1]
            .asset.pipelineState.blendMode ==
            BlendMode::AlphaBlend);
        CHECK(!runtimeMaterials.materials[1]
            .asset.pipelineState.depthWrite);
        auto wrongViews = textureViews;
        wrongViews[0].textureGuid =
            AssetGuid::parse(
                "019f9bce-85b8-7121-890a-0b0c0d0e0f11")
                .value();
        CHECK(!makeRuntimeCanonicalMaterials(
            *typed.data, wrongViews, fallbacks).valid());
        CHECK(runtime.data->primitives[0].primitiveGuid ==
            typed.data->manifest.primitives[0].primitiveGuid);
        CHECK(runtime.data->primitives[0].transparency ==
            typed.data->manifest.primitives[0].transparency);
        CHECK(runtime.data->primitives[0].materialGuid ==
            typed.data->manifest.primitives[0].materialGuid);
        CHECK(runtime.data->primitives[0].materialIndex == -1);
        std::vector<RuntimeMaterialBinding> bindings;
        for (const CookedModelPrimitive& primitive :
            typed.data->manifest.primitives) {
            if (std::ranges::none_of(bindings,
                [&primitive](const RuntimeMaterialBinding& binding) {
                    return binding.materialGuid == primitive.materialGuid;
                })) {
                bindings.push_back({
                    .materialGuid = primitive.materialGuid,
                });
            }
        }
        CHECK(bindings.size() == 2);
        const ResolvedRuntimeModelCpuResult resolved =
            resolveRuntimeModelMaterials(*runtime.data, bindings);
        CHECK(resolved.valid());
        CHECK(resolved.data->materials.size() == 2);
        CHECK(resolved.data->geometry.primitives[0].materialIndex == 0);
        CHECK(resolved.data->geometry.primitives[1].materialIndex == 1);
        CHECK(resolved.data->geometry.primitives[2].materialIndex == 0);
        CHECK(resolved.data->geometry.primitives[3].materialIndex == 1);
        bindings.pop_back();
        const ResolvedRuntimeModelCpuResult unresolved =
            resolveRuntimeModelMaterials(*runtime.data, bindings);
        CHECK(!unresolved.valid());
        CHECK(hasCookErrors(unresolved.diagnostics));
        std::vector<CookDiagnostic> diagnostics;
        const auto model = decodeModel(*artifact.artifact, diagnostics);
        CHECK(model.has_value());
        CHECK(diagnostics.empty());
        CHECK(validateModelProduct(*model).empty());
        CHECK(model->manifest.primitives.size() == 4);
        CHECK(model->vertices.size() == 12);
        CHECK(model->indices.size() == 12);
        CHECK(model->rtPositions.size() == 12);
        CHECK(model->rtIndices.size() == 12);
        CHECK(*typed.data == *model);

        CookedArtifact missingSection = *artifact.artifact;
        missingSection.sections.erase(
            std::ranges::find_if(missingSection.sections,
                [](const CookSection& section) {
                    return section.id == kCookedModelRtIndexSection;
                }));
        const CookedModelReadResult rejected =
            readCookedModelProduct(missingSection);
        CHECK(!rejected.valid());
        CHECK(hasCookErrors(rejected.diagnostics));
        return true;
    }

    bool testPolicyRecookReusesEmbeddedTextureProducts() {
        const AssetMetadataReadResult metadataRead = readAssetMetadata(
            fixtureRoot() / "gltf_model_cooker_fixture.gltf.iridium.meta");
        CHECK(metadataRead.metadata.has_value());
        ImporterRegistry registry;
        registry.registerImporter(std::make_shared<GltfModelImporter>());
        const CookTarget target{
            .platform = "windows-x64",
            .profile = "release",
            .qualityPolicy = "reference",
        };
        PreparedAssetCook first = prepareAssetCook(
            registry, fixtureRoot(), "gltf_model_cooker_fixture.gltf",
            *metadataRead.metadata, target, "m3.4-model-v1");
        CHECK(first.valid());
        std::mutex progressMutex;
        std::vector<AssetCookContext::Progress> progressEvents;
        first.context.progress =
            [&](const AssetCookContext::Progress& progress) {
                std::lock_guard lock(progressMutex);
                progressEvents.push_back(progress);
            };

        TemporaryDirectory temporary;
        LocalDerivedDataCache cache(temporary.path / "ddc", *testTasks);
        const DdcRequestResult firstResult =
            requestPreparedCook(cache, first).get();
        CHECK(firstResult.status == DdcRequestStatus::Built);
        CHECK(firstResult.blob.has_value());
        const auto completedStage =
            [&](std::string_view stage) {
                std::lock_guard lock(progressMutex);
                return std::ranges::any_of(progressEvents,
                    [stage](const AssetCookContext::Progress& progress) {
                        return progress.stage == stage &&
                            progress.total != 0 &&
                            progress.completed == progress.total;
                    });
            };
        CHECK(completedStage("materials"));
        CHECK(completedStage("textures"));
        CHECK(completedStage("geometry"));
        CHECK(completedStage("model-product"));
        CHECK(completedStage("artifact"));

        AssetMetadata changed = *metadataRead.metadata;
        const std::string initialMode = changed.settings.value(
            "transparency_execution_mode", std::string("legacy_two_bucket"));
        changed.settings["transparency_execution_mode"] =
            initialMode == "classified" ? "legacy_two_bucket" : "classified";
        PreparedAssetCook second = prepareAssetCook(
            registry, fixtureRoot(), "gltf_model_cooker_fixture.gltf",
            changed, target, "m3.4-model-v1");
        CHECK(second.valid());
        CHECK(first.cookKey != second.cookKey);
        const DdcRequestResult secondResult =
            requestPreparedCook(cache, second).get();
        CHECK(secondResult.status == DdcRequestStatus::Built);
        CHECK(secondResult.blob.has_value());

        size_t modelArtifacts = 0;
        size_t textureArtifacts = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                temporary.path / "ddc")) {
            if (!entry.is_regular_file() ||
                entry.path().extension() != ".irartifact") {
                continue;
            }
            const CookedArtifactBlob blob =
                readCookedArtifactBlobFile(entry.path());
            const CookedArtifactReadResult artifact =
                readCookedArtifact(blob.bytes, blob.artifactHash);
            CHECK(artifact.valid());
            if (artifact.artifact->artifactType == "iridium.model") {
                ++modelArtifacts;
            }
            else if (artifact.artifact->artifactType == "iridium.texture") {
                ++textureArtifacts;
            }
        }
        CHECK(modelArtifacts == 2);
        CHECK(textureArtifacts == 1);

        const CookedArtifactBlob uncachedSecond =
            buildPreparedArtifact(second);
        CHECK(uncachedSecond.bytes == secondResult.blob->bytes);
        CHECK(uncachedSecond.artifactHash ==
            secondResult.blob->artifactHash);
        return true;
    }

    bool testPrimitiveMaterialCoverageBoundsAndRtParity() {
        const auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        const CookedArtifactBlob blob = buildPreparedArtifact(*prepared);
        const CookedArtifactReadResult artifact =
            readCookedArtifact(blob.bytes, blob.artifactHash);
        CHECK(artifact.valid());
        std::vector<CookDiagnostic> diagnostics;
        const auto model = decodeModel(*artifact.artifact, diagnostics);
        CHECK(model && diagnostics.empty());

        size_t opaqueCount = 0;
        size_t transparentCount = 0;
        size_t mirroredCount = 0;
        std::vector<AssetGuid> opaqueMaterials;
        std::vector<AssetGuid> transparentMaterials;
        for (const CookedModelPrimitive& primitive :
            model->manifest.primitives) {
            CHECK(primitive.winding == ModelWinding::Clockwise);
            CHECK((primitive.attributeMask & ModelAttributeTangent) != 0);
            CHECK((primitive.flags & ModelPrimitiveGeneratedTangent) != 0);
            if (primitive.coverage == ModelCoverage::Opaque) {
                ++opaqueCount;
                opaqueMaterials.push_back(primitive.materialGuid);
                CHECK((primitive.rtFlags & ModelRtOpaque) != 0);
            } else if (primitive.coverage ==
                ModelCoverage::Transparent) {
                ++transparentCount;
                transparentMaterials.push_back(primitive.materialGuid);
                CHECK((primitive.flags & ModelPrimitiveDoubleSided) != 0);
                CHECK((primitive.rtFlags & ModelRtAllowAnyHit) != 0);
            }
            if ((primitive.flags & ModelPrimitiveMirroredTransform) != 0) {
                ++mirroredCount;
                CHECK(primitive.winding == ModelWinding::Clockwise);
                for (uint64_t vertex = primitive.firstVertex;
                    vertex < primitive.firstVertex + primitive.vertexCount;
                    ++vertex) {
                    CHECK(model->vertices[static_cast<size_t>(vertex)]
                        .tangent[3] == -1.0f);
                }
            }

            for (uint64_t item = 0; item < primitive.indexCount; ++item) {
                const uint32_t rasterIndex = model->indices[
                    static_cast<size_t>(primitive.firstIndex + item)];
                const uint32_t rtIndex = model->rtIndices[
                    static_cast<size_t>(primitive.rtFirstIndex + item)];
                CHECK(rasterIndex - primitive.firstVertex == rtIndex);
                CHECK(model->vertices[rasterIndex].position ==
                    model->rtPositions[
                        static_cast<size_t>(
                            primitive.rtFirstPosition + rtIndex)]);
            }
        }
        CHECK(opaqueCount == 2);
        CHECK(transparentCount == 2);
        CHECK(mirroredCount == 2);
        CHECK(opaqueMaterials[0] == opaqueMaterials[1]);
        CHECK(transparentMaterials[0] == transparentMaterials[1]);
        CHECK(opaqueMaterials[0] != transparentMaterials[0]);

        const auto nodeZero = std::ranges::find_if(
            model->manifest.primitives,
            [](const CookedModelPrimitive& primitive) {
                return primitive.sourceNode == 0 &&
                    primitive.sourcePrimitive == 0;
            });
        const auto nodeOne = std::ranges::find_if(
            model->manifest.primitives,
            [](const CookedModelPrimitive& primitive) {
                return primitive.sourceNode == 1 &&
                    primitive.sourcePrimitive == 0;
            });
        CHECK(nodeZero != model->manifest.primitives.end());
        CHECK(nodeOne != model->manifest.primitives.end());
        CHECK(nodeZero->primitiveGuid != nodeOne->primitiveGuid);
        CHECK(nodeZero->bounds.aabbMax[0] == 1.0f);
        CHECK(nodeOne->bounds.aabbMin[0] == 9.0f);
        CHECK(nodeOne->bounds.aabbMax[0] == 10.0f);
        return true;
    }

    bool testOrientationRepairSettingsAndCanonicalWinding() {
        auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        CHECK(prepared->settings.values.at("recalculate_normals") == false);
        CHECK(prepared->settings.values.at("recalculate_tangents") == false);
        CHECK(prepared->settings.values.at("reverse_winding") == false);

        const CookProduct baseline = prepared->importer->cook(
            prepared->source, prepared->settings, prepared->target,
            prepared->context);
        CHECK(!hasCookErrors(baseline.diagnostics));
        const NormalizedImportSettings repaired =
            prepared->importer->normalizeSettings(1, {
                { "bake_node_transforms", true },
                { "generate_missing_tangents", true },
                { "preserve_rt_geometry", true },
                { "recalculate_normals", true },
                { "recalculate_tangents", true },
                { "reverse_winding", true },
            }, true);
        CHECK(repaired.valid());
        CHECK(repaired.canonicalBytes != prepared->settings.canonicalBytes);
        const CookProduct reversed = prepared->importer->cook(
            prepared->source, repaired, prepared->target,
            prepared->context);
        CHECK(!hasCookErrors(reversed.diagnostics));
        CHECK(std::ranges::any_of(reversed.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code == "GLTF_WINDING_REVERSED";
            }));

        const auto readGeometry = [](const CookProduct& product) {
            CookedArtifact artifact{
                .artifactType = product.artifactType,
                .artifactSchemaVersion = product.artifactSchemaVersion,
                .sections = product.sections,
            };
            const CookedModelReadResult decoded =
                readCookedModelProduct(artifact);
            if (!decoded.valid()) {
                return std::pair<std::optional<CookedModelManifest>,
                    std::optional<std::vector<uint32_t>>>{};
            }
            return std::pair{
                std::optional<CookedModelManifest>(decoded.data->manifest),
                std::optional<std::vector<uint32_t>>(decoded.data->indices),
            };
        };
        const auto [baselineManifest, baselineIndices] =
            readGeometry(baseline);
        const auto [reversedManifest, reversedIndices] =
            readGeometry(reversed);
        CHECK(baselineManifest && baselineIndices);
        CHECK(reversedManifest && reversedIndices);
        CHECK(baselineManifest->primitives.size() ==
            reversedManifest->primitives.size());
        for (size_t primitiveIndex = 0;
            primitiveIndex < baselineManifest->primitives.size();
            ++primitiveIndex) {
            const CookedModelPrimitive& before =
                baselineManifest->primitives[primitiveIndex];
            const CookedModelPrimitive& after =
                reversedManifest->primitives[primitiveIndex];
            CHECK(before.winding == ModelWinding::Clockwise);
            CHECK(after.winding == ModelWinding::Clockwise);
            CHECK(before.firstIndex == after.firstIndex);
            CHECK(before.indexCount == after.indexCount);
            for (uint64_t triangle = 0;
                triangle + 2 < before.indexCount;
                triangle += 3) {
                const size_t offset = static_cast<size_t>(
                    before.firstIndex + triangle);
                CHECK(baselineIndices->at(offset) ==
                    reversedIndices->at(offset));
                CHECK(baselineIndices->at(offset + 1) ==
                    reversedIndices->at(offset + 2));
                CHECK(baselineIndices->at(offset + 2) ==
                    reversedIndices->at(offset + 1));
            }
        }
        return true;
    }

    bool testSubassetOrderDoesNotAffectCookAndMissingGuidFails() {
        auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        const CookProduct baseline = prepared->importer->cook(
            prepared->source, prepared->settings, prepared->target,
            prepared->context);
        CHECK(!hasCookErrors(baseline.diagnostics));

        std::reverse(prepared->context.subassets.begin(),
            prepared->context.subassets.end());
        const CookProduct reordered = prepared->importer->cook(
            prepared->source, prepared->settings, prepared->target,
            prepared->context);
        CHECK(!hasCookErrors(reordered.diagnostics));
        CHECK(baseline.sections == reordered.sections);

        prepared->context.subassets.erase(
            std::ranges::find_if(prepared->context.subassets,
                [](const SubassetMetadata& subasset) {
                    return subasset.sourceKey ==
                        "nodes/1/meshes/0/primitives/1";
                }));
        const CookProduct missing = prepared->importer->cook(
            prepared->source, prepared->settings, prepared->target,
            prepared->context);
        CHECK(hasCookErrors(missing.diagnostics));
        CHECK(missing.sections.empty());
        CHECK(std::ranges::any_of(missing.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code ==
                    "GLTF_PRIMITIVE_GUID_MISSING";
            }));

        prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        prepared->context.subassets.erase(
            std::ranges::find_if(prepared->context.subassets,
                [](const SubassetMetadata& subasset) {
                    return subasset.sourceKey == "images/0";
                }));
        const CookProduct missingImage =
            prepared->importer->cook(
                prepared->source, prepared->settings,
                prepared->target, prepared->context);
        CHECK(hasCookErrors(missingImage.diagnostics));
        CHECK(missingImage.sections.empty());
        CHECK(std::ranges::any_of(
            missingImage.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code ==
                    "GLTF_IMAGE_GUID_MISSING";
            }));
        return true;
    }

    bool testMalformedAccessorFailsDeterministically() {
        GltfModelImporter importer;
        const auto settings = importer.normalizeSettings(1, {
            { "bake_node_transforms", true },
            { "generate_missing_tangents", true },
            { "preserve_rt_geometry", true },
        }, true);
        CHECK(settings.valid());
        std::vector<std::byte> bytes =
            readFile(fixtureRoot() / "gltf_model_cooker_fixture.gltf");
        CHECK(!bytes.empty());
        std::string text(
            reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const size_t count = text.find("\"count\": 3");
        CHECK(count != std::string::npos);
        text.replace(count, std::string("\"count\": 3").size(),
            "\"count\": 4");
        bytes.assign(
            reinterpret_cast<const std::byte*>(text.data()),
            reinterpret_cast<const std::byte*>(text.data() + text.size()));

        const ParsedSourceAsset first = importer.parse({
            .relativePath = "gltf_model_cooker_fixture.gltf",
            .resolvedPath =
                fixtureRoot() / "gltf_model_cooker_fixture.gltf",
            .bytes = bytes,
        }, settings);
        const ParsedSourceAsset second = importer.parse({
            .relativePath = "gltf_model_cooker_fixture.gltf",
            .resolvedPath =
                fixtureRoot() / "gltf_model_cooker_fixture.gltf",
            .bytes = bytes,
        }, settings);
        CHECK(hasCookErrors(first.diagnostics));
        CHECK(first.documentBytes.empty());
        CHECK(first.diagnostics.size() == second.diagnostics.size());
        CHECK(first.diagnostics.back().code == second.diagnostics.back().code);
        CHECK(first.diagnostics.back().message ==
            second.diagnostics.back().message);
        return true;
    }

    bool testMetadataDiscoveryAvoidsCookDocumentAndCancels() {
        GltfModelImporter importer;
        const auto settings =
            importer.normalizeSettings(
                1, {
                    { "bake_node_transforms", true },
                    { "generate_missing_tangents", true },
                    { "preserve_rt_geometry", true },
                }, true);
        CHECK(settings.valid());
        const auto path =
            fixtureRoot() /
            "gltf_model_cooker_fixture.gltf";
        const auto bytes =
            readFile(path);
        const ParsedSourceAsset metadata =
            importer.parse({
                .relativePath =
                    path.filename(),
                .resolvedPath = path,
                .bytes = bytes,
                .metadataOnly = true,
            }, settings);
        CHECK(!hasCookErrors(
            metadata.diagnostics));
        CHECK(metadata.documentBytes.empty());
        CHECK(metadata.subassetPayloads.empty());
        CHECK(metadata.discoveredSubassets.size() ==
            7);

        std::stop_source stop;
        stop.request_stop();
        const ParsedSourceAsset cancelled =
            importer.parse({
                .relativePath =
                    path.filename(),
                .resolvedPath = path,
                .bytes = bytes,
                .stopToken =
                    stop.get_token(),
                .metadataOnly = true,
            }, settings);
        CHECK(hasCookErrors(
            cancelled.diagnostics));
        CHECK(cancelled.documentBytes.empty());
        CHECK(cancelled.diagnostics.back()
            .message.find("cancelled") !=
            std::string::npos);
        return true;
    }

    bool testMetadataDiscoveryRejectsUnresolvedGitLfsDependencies() {
        TemporaryDirectory temporary;
        const auto gltfPath =
            temporary.path / "lfs.gltf";
        {
            std::ofstream pointer(
                temporary.path / "white.png",
                std::ios::binary);
            pointer <<
                "version https://git-lfs.github.com/spec/v1\n"
                "oid sha256:e2ab2939dd0b2c771b68c418987fb9fdfb60e7f2a5e3f9a3a646e2571ec20b15\n"
                "size 70\n";
            std::ofstream gltf(
                gltfPath,
                std::ios::binary);
            gltf << R"({
  "asset": { "version": "2.0" },
  "scene": 0,
  "scenes": [{ "nodes": [0] }],
  "nodes": [{ "mesh": 0 }],
  "meshes": [{ "primitives": [{}] }],
  "images": [{ "uri": "white.png", "mimeType": "image/png" }]
})";
        }
        GltfModelImporter importer;
        const auto settings =
            importer.normalizeSettings(1, {
                { "bake_node_transforms", true },
                { "generate_missing_tangents", true },
                { "preserve_rt_geometry", true },
            }, true);
        CHECK(settings.valid());
        const ParsedSourceAsset parsed =
            importer.parse({
                .relativePath =
                    gltfPath.filename(),
                .resolvedPath = gltfPath,
                .bytes = readFile(gltfPath),
                .metadataOnly = true,
            }, settings);
        CHECK(hasCookErrors(
            parsed.diagnostics));
        CHECK(parsed.diagnostics.back()
            .message.find(
                "image 0 dependency 'white.png'") !=
            std::string::npos);
        CHECK(parsed.diagnostics.back()
            .message.find("Git LFS") !=
            std::string::npos);
        return true;
    }

    bool testUniformImportScaleAffectsAllGeometry() {
        auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        const CookProduct baseline =
            prepared->importer->cook(
                prepared->source,
                prepared->settings,
                prepared->target,
                prepared->context);
        CHECK(!hasCookErrors(
            baseline.diagnostics));
        const NormalizedImportSettings scaled =
            prepared->importer->normalizeSettings(
                1, {
                    { "bake_node_transforms", true },
                    { "generate_missing_tangents", true },
                    { "import_scale", 0.01 },
                    { "preserve_rt_geometry", true },
                }, true);
        CHECK(scaled.valid());
        const CookProduct reduced =
            prepared->importer->cook(
                prepared->source, scaled,
                prepared->target,
                prepared->context);
        CHECK(!hasCookErrors(
            reduced.diagnostics));
        const auto baselineSection =
            std::ranges::find_if(
                baseline.sections,
                [](const CookSection& section) {
                    return section.id ==
                        kCookedModelVertexSection;
                });
        const auto reducedSection =
            std::ranges::find_if(
                reduced.sections,
                [](const CookSection& section) {
                    return section.id ==
                        kCookedModelVertexSection;
                });
        CHECK(baselineSection !=
            baseline.sections.end());
        CHECK(reducedSection !=
            reduced.sections.end());
        std::vector<CookDiagnostic> diagnostics;
        const auto baselineVertices =
            readModelVertices(
                baselineSection->bytes,
                diagnostics);
        const auto reducedVertices =
            readModelVertices(
                reducedSection->bytes,
                diagnostics);
        CHECK(baselineVertices &&
            reducedVertices &&
            diagnostics.empty());
        CHECK(baselineVertices->size() ==
            reducedVertices->size());
        for (size_t index = 0;
            index < baselineVertices->size();
            ++index) {
            for (size_t axis = 0;
                axis < 3; ++axis) {
                CHECK(std::abs(
                    reducedVertices->at(index)
                        .position[axis] -
                    baselineVertices->at(index)
                        .position[axis] *
                        0.01f) < 1.0e-5f);
            }
            for (size_t axis = 0;
                axis < 3; ++axis) {
                CHECK(std::abs(
                    reducedVertices->at(index)
                        .normal[axis] -
                    baselineVertices->at(index)
                        .normal[axis]) <
                    1.0e-5f);
            }
        }
        return true;
    }

    bool testDegenerateAuthoredTangentsAreRegenerated() {
        auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        nlohmann::ordered_json parsed =
            expandIntermediate(prepared->source.documentBytes);
        auto& vertex =
            parsed.at("primitives").at(0).at("vertices").at(0);
        vertex["tangent"] = vertex.at("normal");
        vertex["tangent"].push_back(1.0f);
        prepared->source.documentBytes = packIntermediate(parsed);

        const CookProduct product =
            prepared->importer->cook(
                prepared->source,
                prepared->settings,
                prepared->target,
                prepared->context);
        CHECK(!hasCookErrors(
            product.diagnostics));
        const auto warning =
            std::ranges::find_if(
                product.diagnostics,
                [](const CookDiagnostic&
                    diagnostic) {
                    return diagnostic.code ==
                        "GLTF_TANGENT_REGENERATED";
                });
        CHECK(warning !=
            product.diagnostics.end());
        CHECK(warning->field ==
            "nodes/0/meshes/0/primitives/0");
        const auto manifestSection =
            std::ranges::find_if(
                product.sections,
                [](const CookSection&
                    section) {
                    return section.id ==
                        kCookedModelManifestSection;
                });
        CHECK(manifestSection !=
            product.sections.end());
        std::vector<CookDiagnostic>
            manifestDiagnostics;
        const auto manifest =
            readModelManifest(
                manifestSection->bytes,
                manifestDiagnostics);
        CHECK(manifest.has_value());
        CHECK(manifestDiagnostics.empty());
        CHECK((manifest->primitives[0].flags &
            ModelPrimitiveGeneratedTangent) != 0);
        return true;
    }

    bool testWarmReceiptAvoidsSourceParse() {
        const auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        const CookedArtifactBlob blob =
            buildPreparedArtifact(*prepared);
        const std::filesystem::path cacheRoot =
            std::filesystem::temp_directory_path() /
            ("iridium-m3-4-receipt-" +
                createAssetGuidV7().toString());
        {
            LocalDerivedDataCache cache(cacheRoot, *testTasks);
            CHECK(storePreparedCookReceipt(cache,
                "gltf_model_cooker_fixture.gltf", *prepared).empty());
            CHECK(cache.storeAtomic(prepared->cookKey, blob).empty());

            const auto metadata = readAssetMetadata(
                fixtureRoot() /
                    "gltf_model_cooker_fixture.gltf.iridium.meta");
            CHECK(metadata.metadata.has_value());
            ImporterRegistry registry;
            registry.registerImporter(
                std::make_shared<GltfModelImporter>());
            std::vector<CookDiagnostic> diagnostics;
            const auto warm = tryPrepareAssetCookFromReceipt(
                registry, cache, fixtureRoot(),
                "gltf_model_cooker_fixture.gltf",
                *metadata.metadata, prepared->target,
                "m3.4-model-v1", diagnostics);
            CHECK(warm.has_value());
            CHECK(warm->valid());
            CHECK(warm->cookKey == prepared->cookKey);
            CHECK(warm->source.documentBytes.empty());
            CHECK(warm->resolvedDependencies ==
                prepared->resolvedDependencies);
            CHECK(diagnostics.empty());
        }
        std::error_code error;
        std::filesystem::remove_all(cacheRoot, error);
        CHECK(!error);
        return true;
    }

    bool testTriangleConnectedComponentContract() {
        const std::array<uint32_t, 12> indices{
            0, 1, 2,
            2, 1, 3,
            4, 5, 6,
            6, 5, 7,
        };
        const auto components = findTriangleConnectedComponents(indices);
        CHECK(components.size() == 2);
        CHECK(components[0].sourceTriangleSeed == 0);
        CHECK(components[0].sourceTriangleIndices ==
            std::vector<uint32_t>({ 0, 1 }));
        CHECK(components[1].sourceTriangleSeed == 2);
        CHECK(components[1].sourceTriangleIndices ==
            std::vector<uint32_t>({ 2, 3 }));

        const std::array<uint32_t, 6> pointTouch{
            0, 1, 2,
            2, 3, 4,
        };
        CHECK(findTriangleConnectedComponents(pointTouch).size() == 2);
        bool rejected = false;
        try {
            (void)findTriangleConnectedComponents(
                std::span<const uint32_t>(indices).first(11));
        }
        catch (const std::invalid_argument&) {
            rejected = true;
        }
        CHECK(rejected);
        return true;
    }

    bool testOpaqueTriangleOptimizationContract() {
        std::vector<uint32_t> indices{ 0, 1, 2 };
        for (uint32_t triangle = 1; triangle <= 11; ++triangle) {
            const uint32_t first = 3 + (triangle - 1) * 3;
            indices.insert(indices.end(), { first, first + 1, first + 2 });
        }
        indices.insert(indices.end(), { 0, 2, 40, 1, 2, 0 });
        std::vector<uint32_t> source(14);
        std::iota(source.begin(), source.end(), 0u);
        std::ranges::reverse(source);
        const ModelTriangleOptimization optimized =
            optimizeModelTriangleOrder(indices, source, 41);
        CHECK(optimized.redundantTriangleCount == 1);
        CHECK(optimized.cacheMissesSaved > 0);
        CHECK(optimized.sourceTriangleIndices.size() == 13);
        CHECK(optimized.sourceTriangleIndices[0] == 0);
        CHECK(optimized.sourceTriangleIndices[1] == 12);
        CHECK(std::ranges::find(optimized.sourceTriangleIndices, 13) ==
            optimized.sourceTriangleIndices.end());
        const ModelTriangleOptimization repeated =
            optimizeModelTriangleOrder(indices, source, 41);
        CHECK(repeated.sourceTriangleIndices ==
            optimized.sourceTriangleIndices);
        return true;
    }

    bool testClosedTriangleTopologyContract() {
        const std::array<glm::vec3, 4> tetrahedron{
            glm::vec3{ 0.0f, 0.0f, 0.0f },
            glm::vec3{ 1.0f, 0.0f, 0.0f },
            glm::vec3{ 0.0f, 1.0f, 0.0f },
            glm::vec3{ 0.0f, 0.0f, 1.0f },
        };
        const std::array<uint32_t, 12> closed{
            0, 2, 1,
            0, 1, 3,
            1, 2, 3,
            0, 3, 2,
        };
        constexpr std::array<uint32_t, 4> allFaces{ 0, 1, 2, 3 };
        const ClosedTriangleTopologyAnalysis valid =
            analyzeClosedTriangleTopology(tetrahedron, closed, allFaces);
        CHECK(valid.validClosed());
        CHECK(valid.triangleCount == 4);
        CHECK(valid.boundaryEdgeCount == 0);
        CHECK(valid.nonManifoldEdgeCount == 0);
        CHECK(valid.inconsistentOrientationEdgeCount == 0);
        CHECK(valid.degenerateTriangleCount == 0);
        CHECK(valid.signedVolume > 0.0);

        constexpr std::array<uint32_t, 3> openFaces{ 0, 1, 2 };
        const ClosedTriangleTopologyAnalysis open =
            analyzeClosedTriangleTopology(tetrahedron, closed, openFaces);
        CHECK(!open.validClosed());
        CHECK(open.boundaryEdgeCount == 3);

        std::array<uint32_t, 12> inconsistent = closed;
        std::swap(inconsistent[1], inconsistent[2]);
        const ClosedTriangleTopologyAnalysis orientation =
            analyzeClosedTriangleTopology(
                tetrahedron, inconsistent, allFaces);
        CHECK(!orientation.validClosed());
        CHECK(orientation.inconsistentOrientationEdgeCount > 0);

        const std::array<glm::vec3, 4> flat{
            glm::vec3{ 0.0f, 0.0f, 0.0f },
            glm::vec3{ 1.0f, 0.0f, 0.0f },
            glm::vec3{ 0.0f, 1.0f, 0.0f },
            glm::vec3{ 1.0f, 1.0f, 0.0f },
        };
        const ClosedTriangleTopologyAnalysis zeroVolume =
            analyzeClosedTriangleTopology(flat, closed, allFaces);
        CHECK(!zeroVolume.validClosed());
        CHECK(zeroVolume.signedVolume == 0.0);

        bool rejected = false;
        try {
            constexpr std::array<uint32_t, 1> invalidFace{ 4 };
            (void)analyzeClosedTriangleTopology(
                tetrahedron, closed, invalidFace);
        }
        catch (const std::invalid_argument&) {
            rejected = true;
        }
        CHECK(rejected);
        return true;
    }

    bool testLayeredTopologyCookResolution() {
        const auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        std::vector<std::byte> gltfBytes = readFile(
            fixtureRoot() / "gltf_model_cooker_fixture.gltf");
        CHECK(!gltfBytes.empty());
        nlohmann::ordered_json gltf = nlohmann::ordered_json::parse(
            reinterpret_cast<const char*>(gltfBytes.data()),
            reinterpret_cast<const char*>(gltfBytes.data() +
                gltfBytes.size()));
        gltf["extensionsUsed"] = {
            "KHR_materials_transmission",
            "KHR_materials_volume",
        };
        gltf["materials"][1]["extensions"] = {
            { "KHR_materials_transmission", {
                { "transmissionFactor", 1.0f },
            } },
            { "KHR_materials_volume", {
                { "thicknessFactor", 0.75f },
                { "attenuationDistance", 2.0f },
                { "attenuationColor", { 0.8f, 0.9f, 1.0f } },
            } },
        };
        const std::string encodedGltf = gltf.dump();
        gltfBytes.assign(
            reinterpret_cast<const std::byte*>(encodedGltf.data()),
            reinterpret_cast<const std::byte*>(encodedGltf.data() +
                encodedGltf.size()));
        TemporaryDirectory temporary;
        const std::filesystem::path modifiedPath =
            temporary.path / "gltf_model_cooker_fixture.gltf";
        {
            std::ofstream output(modifiedPath, std::ios::binary);
            output.write(encodedGltf.data(),
                static_cast<std::streamsize>(encodedGltf.size()));
        }

        GltfModelImporter importer;
        nlohmann::ordered_json settingsValues = prepared->settings.values;
        settingsValues["transparency_execution_mode"] = "classified";
        const NormalizedImportSettings settings =
            importer.normalizeSettings(2, settingsValues, true);
        CHECK(settings.valid());
        ParsedSourceAsset parsed = importer.parse({
            .relativePath = "gltf_model_cooker_fixture.gltf",
            .resolvedPath = modifiedPath,
            .bytes = gltfBytes,
        }, settings);
        CHECK(!hasCookErrors(parsed.diagnostics));

        nlohmann::ordered_json intermediate =
            expandIntermediate(parsed.documentBytes);
        const std::array<std::array<float, 3>, 4> positions{
            std::array<float, 3>{ 0.0f, 0.0f, 0.0f },
            std::array<float, 3>{ 1.0f, 0.0f, 0.0f },
            std::array<float, 3>{ 0.0f, 1.0f, 0.0f },
            std::array<float, 3>{ 0.0f, 0.0f, 1.0f },
        };
        const std::array<uint32_t, 12> closed{
            0, 2, 1,
            0, 1, 3,
            1, 2, 3,
            0, 3, 2,
        };
        for (nlohmann::ordered_json& primitive :
                intermediate.at("primitives")) {
            if (primitive.at("material_index").get<int64_t>() != 1)
                continue;
            nlohmann::ordered_json vertices =
                nlohmann::ordered_json::array();
            for (const auto& position : positions) {
                nlohmann::ordered_json vertex =
                    primitive.at("vertices").front();
                vertex["position"] = position;
                vertices.push_back(std::move(vertex));
            }
            primitive["vertices"] = std::move(vertices);
            primitive["indices"] = closed;
        }
        const auto cookIntermediate = [&](nlohmann::ordered_json document) {
            ParsedSourceAsset source = parsed;
            source.documentBytes = packIntermediate(std::move(document));
            return importer.cook(source, settings, prepared->target,
                prepared->context);
        };

        const CookProduct valid = cookIntermediate(intermediate);
        CHECK(!hasCookErrors(valid.diagnostics));
        const CookSection* validManifestSection = nullptr;
        for (const CookSection& section : valid.sections) {
            if (section.id == kCookedModelManifestSection)
                validManifestSection = &section;
        }
        CHECK(validManifestSection);
        std::vector<CookDiagnostic> diagnostics;
        const auto validManifest = readModelManifest(
            validManifestSection->bytes, diagnostics);
        CHECK(validManifest && diagnostics.empty());
        uint32_t layeredCount = 0;
        for (const CookedModelPrimitive& primitive :
                validManifest->primitives) {
            if (primitive.transparency.resolvedClass ==
                    TransparencyClass::LayeredGlass) {
                ++layeredCount;
                CHECK((primitive.transparency.flags &
                    CompiledTransparencyFallbackApplied) == 0);
            }
        }
        CHECK(layeredCount == 2);
        CHECK(std::ranges::count_if(valid.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code ==
                    "GLTF_TRANSPARENCY_CLOSED_TOPOLOGY";
            }) == 2);

        for (nlohmann::ordered_json& primitive :
                intermediate.at("primitives")) {
            if (primitive.at("material_index").get<int64_t>() == 1)
                primitive["indices"] = std::vector<uint32_t>(
                    closed.begin(), closed.begin() + 9);
        }
        const CookProduct invalid = cookIntermediate(intermediate);
        CHECK(!hasCookErrors(invalid.diagnostics));
        const CookSection* invalidManifestSection = nullptr;
        for (const CookSection& section : invalid.sections) {
            if (section.id == kCookedModelManifestSection)
                invalidManifestSection = &section;
        }
        CHECK(invalidManifestSection);
        diagnostics.clear();
        const auto invalidManifest = readModelManifest(
            invalidManifestSection->bytes, diagnostics);
        CHECK(invalidManifest && diagnostics.empty());
        uint32_t fallbackCount = 0;
        for (const CookedModelPrimitive& primitive :
                invalidManifest->primitives) {
            if (primitive.transparency.requestedClass ==
                    TransparencyClass::Auto &&
                primitive.transparency.resolvedClass ==
                    TransparencyClass::ThinGlass &&
                (primitive.transparency.flags &
                    CompiledTransparencyFallbackApplied) != 0) {
                ++fallbackCount;
            }
        }
        CHECK(fallbackCount == 2);
        CHECK(std::ranges::count_if(invalid.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code ==
                    "GLTF_TRANSPARENCY_LAYERED_TOPOLOGY_INVALID";
            }) == 2);
        return true;
    }

    bool testDisconnectedTransparentPrimitiveCookSplit() {
        auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        nlohmann::ordered_json parsed =
            expandIntermediate(prepared->source.documentBytes);
        const auto transparentMaterial = std::ranges::find_if(
            parsed.at("materials"), [](const nlohmann::ordered_json& material) {
                return material.at("coverage").get<uint32_t>() ==
                    static_cast<uint32_t>(ModelCoverage::Transparent);
            });
        CHECK(transparentMaterial != parsed.at("materials").end());
        const int64_t transparentMaterialIndex =
            transparentMaterial->at("source_index").get<int64_t>();
        auto transparentPrimitive = std::ranges::find_if(
            parsed.at("primitives"), [&](const nlohmann::ordered_json& primitive) {
                return primitive.at("material_index").get<int64_t>() ==
                    transparentMaterialIndex;
            });
        CHECK(transparentPrimitive != parsed.at("primitives").end());
        auto& vertices = transparentPrimitive->at("vertices");
        auto& indices = transparentPrimitive->at("indices");
        CHECK(indices.size() >= 3);
        const uint32_t firstNewVertex = static_cast<uint32_t>(vertices.size());
        for (size_t corner = 0; corner < 3; ++corner) {
            nlohmann::ordered_json vertex = vertices.at(
                indices.at(corner).get<uint32_t>());
            vertex.at("position").at(0) =
                vertex.at("position").at(0).get<float>() + 100.0f;
            vertices.push_back(std::move(vertex));
            indices.push_back(firstNewVertex + static_cast<uint32_t>(corner));
        }
        const uint32_t sourceTriangleSeed =
            static_cast<uint32_t>(indices.size() / 3 - 1);
        const uint32_t sourceNode =
            transparentPrimitive->at("source_node").get<uint32_t>();
        const uint32_t sourceMesh =
            transparentPrimitive->at("source_mesh").get<uint32_t>();
        const uint32_t sourcePrimitive =
            transparentPrimitive->at("source_primitive").get<uint32_t>();
        const std::string sourceKey = "nodes/" + std::to_string(sourceNode) +
            "/meshes/" + std::to_string(sourceMesh) + "/primitives/" +
            std::to_string(sourcePrimitive);
        const auto metadata = std::ranges::find_if(prepared->context.subassets,
            [&](const SubassetMetadata& subasset) {
                return subasset.sourceKey == sourceKey;
            });
        CHECK(metadata != prepared->context.subassets.end());

        prepared->source.documentBytes = packIntermediate(parsed);
        const CookProduct first = prepared->importer->cook(prepared->source,
            prepared->settings, prepared->target, prepared->context);
        const CookProduct second = prepared->importer->cook(prepared->source,
            prepared->settings, prepared->target, prepared->context);
        CHECK(!hasCookErrors(first.diagnostics));
        CHECK(first.sections == second.sections);
        const CookSection* manifestSection = nullptr;
        for (const CookSection& section : first.sections) {
            if (section.id == kCookedModelManifestSection)
                manifestSection = &section;
        }
        CHECK(manifestSection);
        std::vector<CookDiagnostic> diagnostics;
        const auto manifest = readModelManifest(manifestSection->bytes,
            diagnostics);
        CHECK(manifest && diagnostics.empty());
        std::vector<const CookedModelPrimitive*> connected;
        for (const CookedModelPrimitive& primitive : manifest->primitives) {
            if (primitive.sourcePrimitiveGuid == metadata->guid)
                connected.push_back(&primitive);
        }
        CHECK(connected.size() == 2);
        CHECK(connected[0]->primitiveGuid != connected[1]->primitiveGuid);
        CHECK(connected[0]->sourceKey == sourceKey + "/components/0");
        CHECK(connected[1]->sourceKey == sourceKey + "/components/" +
            std::to_string(sourceTriangleSeed));
        CHECK(connected[0]->firstIndex + connected[0]->indexCount ==
            connected[1]->firstIndex);
        CHECK(connected[0]->bounds.aabbMax[0] <
            connected[1]->bounds.aabbMin[0]);
        CHECK(std::ranges::any_of(first.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code ==
                    "GLTF_TRANSPARENT_COMPONENT_SPLIT";
            }));
        return true;
    }

    bool testTransparencyPolicySettingsCookAndRuntimeRoundTrip() {
        GltfModelImporter importer;
        const NormalizedImportSettings migrated =
            importer.normalizeSettings(1, {
                { "bake_node_transforms", true },
                { "generate_missing_tangents", true },
                { "preserve_rt_geometry", true },
            }, true);
        CHECK(migrated.valid());
        CHECK(migrated.schemaVersion == 2);
        CHECK(migrated.values.at("transparency_execution_mode") ==
            "legacy_two_bucket");
        CHECK(migrated.values.at("transparency_policies").empty());

        const NormalizedImportSettings currentDefault =
            importer.normalizeSettings(2, nlohmann::json::object(), true);
        CHECK(currentDefault.valid());
        CHECK(currentDefault.schemaVersion == 2);
        CHECK(currentDefault.values.at("generate_lods") == false);
        const auto lodSettings = importer.normalizeSettings(2,
            {{ "generate_lods", true }}, true);
        CHECK(lodSettings.valid());
        CHECK(lodSettings.values.at("generate_lods") == true);
        CHECK(!lodSettings.values.contains("lod_allow_boundary_collapse"));
        CHECK(!lodSettings.values.contains("lod_split_boundary_fans"));
        CHECK(!lodSettings.values.contains("lod_transactional_orientation"));
        CHECK(!lodSettings.values.contains("lod_transactional_topology"));
        const auto boundaryLodSettings = importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_allow_boundary_collapse", true },
        }, true);
        CHECK(boundaryLodSettings.valid());
        CHECK(boundaryLodSettings.values.at("lod_allow_boundary_collapse") == true);
        CHECK(boundaryLodSettings.canonicalBytes != lodSettings.canonicalBytes);
        const auto splitFanLodSettings = importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_allow_boundary_collapse", true },
            { "lod_split_boundary_fans", true },
        }, true);
        CHECK(splitFanLodSettings.valid());
        CHECK(splitFanLodSettings.values.at("lod_split_boundary_fans") == true);
        CHECK(splitFanLodSettings.canonicalBytes !=
            boundaryLodSettings.canonicalBytes);
        const auto transactionalLodSettings = importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_allow_boundary_collapse", true },
            { "lod_split_boundary_fans", true },
            { "lod_transactional_orientation", true },
        }, true);
        CHECK(transactionalLodSettings.valid());
        CHECK(transactionalLodSettings.values.at(
            "lod_transactional_orientation") == true);
        CHECK(transactionalLodSettings.canonicalBytes !=
            splitFanLodSettings.canonicalBytes);
        const auto topologyTransactionalLodSettings = importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_allow_boundary_collapse", true },
            { "lod_split_boundary_fans", true },
            { "lod_transactional_orientation", true },
            { "lod_transactional_topology", true },
        }, true);
        CHECK(topologyTransactionalLodSettings.valid());
        CHECK(topologyTransactionalLodSettings.values.at(
            "lod_transactional_topology") == true);
        CHECK(topologyTransactionalLodSettings.canonicalBytes !=
            transactionalLodSettings.canonicalBytes);
        CHECK(!importer.normalizeSettings(2,
            {{ "lod_allow_boundary_collapse", true }}, true).valid());
        CHECK(!importer.normalizeSettings(2,
            {{ "lod_split_boundary_fans", true }}, true).valid());
        CHECK(!importer.normalizeSettings(2,
            {{ "lod_transactional_orientation", true }}, true).valid());
        CHECK(!importer.normalizeSettings(2,
            {{ "lod_transactional_topology", true }}, true).valid());
        CHECK(!importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_allow_boundary_collapse", "yes" },
        }, true).valid());
        CHECK(!importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_split_boundary_fans", "yes" },
        }, true).valid());
        CHECK(!importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_transactional_orientation", "yes" },
        }, true).valid());
        CHECK(!importer.normalizeSettings(2, {
            { "generate_lods", true },
            { "lod_transactional_topology", "yes" },
        }, true).valid());
        CHECK(!importer.normalizeSettings(2,
            {{ "generate_lods", "yes" }}, true).valid());
        CHECK(currentDefault.values.at("transparency_execution_mode") ==
            "classified");
        const NormalizedImportSettings currentUnknownExecution =
            importer.normalizeSettings(2, {
                { "transparency_execution_mode", "future_renderer" },
            }, true);
        CHECK(currentUnknownExecution.valid());
        CHECK(currentUnknownExecution.values.at(
            "transparency_execution_mode") == "classified");
        CHECK(std::ranges::any_of(currentUnknownExecution.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code ==
                    "GLTF_TRANSPARENCY_EXECUTION_UNKNOWN";
            }));
        const NormalizedImportSettings explicitLegacyComparison =
            importer.normalizeSettings(2, {
                { "transparency_execution_mode", "legacy_two_bucket" },
            }, true);
        CHECK(explicitLegacyComparison.valid());
        CHECK(explicitLegacyComparison.values.at(
            "transparency_execution_mode") == "legacy_two_bucket");

        const std::string materialGuid =
            "019f9bce-85b8-7102-8405-060708090a0b";
        const std::string primitiveGuid =
            "019f9bce-85b8-7111-8607-08090a0b0c0d";
        const NormalizedImportSettings authored =
            importer.normalizeSettings(2, {
                { "bake_node_transforms", true },
                { "generate_missing_tangents", true },
                { "preserve_rt_geometry", true },
                { "transparency_execution_mode", "classified" },
                { "transparency_policies", {
                    { materialGuid, {
                        { "schema_version", 1 },
                        { "class", "weighted_oit" },
                        { "quality", "hero4" },
                        { "priority", 12 },
                        { "thin_sheet_thickness_m", 0.25 },
                    } },
                    { primitiveGuid, {
                        { "schema_version", 1 },
                        { "class", "thin_glass" },
                        { "quality", "cinematic8" },
                        { "priority", 31 },
                        { "thin_sheet_thickness_m", 0.5 },
                    } },
                } },
            }, true);
        CHECK(authored.valid());
        CHECK(authored.schemaVersion == 2);
        CHECK(authored.canonicalBytes != migrated.canonicalBytes);

        const NormalizedImportSettings unknown =
            importer.normalizeSettings(2, {
                { "transparency_policies", {
                    { materialGuid, {
                        { "schema_version", 1 },
                        { "class", "future_class" },
                        { "quality", "future_quality" },
                        { "thin_sheet_thickness_m", -1.0 },
                        { "future_field", true },
                    } },
                } },
            }, true);
        CHECK(unknown.valid());
        CHECK(unknown.values.at("transparency_policies")
            .at(materialGuid).at("class") == "auto");
        CHECK(unknown.values.at("transparency_policies")
            .at(materialGuid).at("quality") == "ordinary2");
        CHECK(unknown.values.at("transparency_policies")
            .at(materialGuid).at("thin_sheet_thickness_m") == 0.0f);
        CHECK(unknown.diagnostics.size() >= 4);

        const NormalizedImportSettings malformed =
            importer.normalizeSettings(2, {
                { "transparency_policies", {
                    { materialGuid, {
                        { "schema_version", "one" },
                        { "class", 7 },
                        { "quality", false },
                        { "priority", "high" },
                        { "thin_sheet_thickness_m",
                            nlohmann::json::array() },
                    } },
                } },
            }, true);
        CHECK(malformed.valid());
        const nlohmann::json& safePolicy = malformed.values.at(
            "transparency_policies").at(materialGuid);
        CHECK(safePolicy.at("class") == "auto");
        CHECK(safePolicy.at("quality") == "ordinary2");
        CHECK(safePolicy.at("priority") == 0);
        CHECK(safePolicy.at("thin_sheet_thickness_m") == 0.0f);
        CHECK(!malformed.diagnostics.empty());

        auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        const CookProduct product = prepared->importer->cook(
            prepared->source, authored, prepared->target,
            prepared->context);
        CHECK(!hasCookErrors(product.diagnostics));
        CHECK(std::ranges::none_of(product.diagnostics,
            [](const CookDiagnostic& diagnostic) {
                return diagnostic.code ==
                    "GLTF_TRANSPARENCY_CLASSIFIED_DEFERRED";
            }));
        const CookSection* manifestSection = nullptr;
        const CookSection* materialSection = nullptr;
        for (const CookSection& section : product.sections) {
            if (section.id == kCookedModelManifestSection) {
                manifestSection = &section;
            } else if (section.id == kCookedModelMaterialSection) {
                materialSection = &section;
            }
        }
        CHECK(manifestSection && materialSection);
        std::vector<CookDiagnostic> diagnostics;
        const auto manifest = readModelManifest(
            manifestSection->bytes, diagnostics);
        const auto materials = readModelMaterials(
            materialSection->bytes, diagnostics);
        CHECK(manifest && materials && diagnostics.empty());
        CHECK(manifest->transparencyExecutionMode ==
            TransparencyExecutionMode::Classified);
        const AssetGuid materialId = AssetGuid::parse(materialGuid).value();
        const auto material = std::ranges::find_if(*materials,
            [&materialId](const CookedModelMaterial& candidate) {
                return candidate.materialGuid == materialId;
            });
        CHECK(material != materials->end());
        CHECK(material->compiled.transparency.requestedClass ==
            TransparencyClass::WeightedOit);
        CHECK(material->compiled.transparency.resolvedClass ==
            TransparencyClass::WeightedOit);
        CHECK(material->compiled.transparency.quality ==
            TransparencyQuality::Hero4);
        CHECK(material->compiled.transparency.priority == 12);
        CHECK(material->compiled.transparency.thinSheetThicknessMeters ==
            0.25f);

        const AssetGuid primitiveId = AssetGuid::parse(primitiveGuid).value();
        const auto primitive = std::ranges::find_if(manifest->primitives,
            [&primitiveId](const CookedModelPrimitive& candidate) {
                return candidate.sourcePrimitiveGuid == primitiveId;
            });
        CHECK(primitive != manifest->primitives.end());
        CHECK(primitive->transparency.requestedClass ==
            TransparencyClass::ThinGlass);
        CHECK(primitive->transparency.resolvedClass ==
            TransparencyClass::ThinGlass);
        CHECK(primitive->transparency.quality ==
            TransparencyQuality::Cinematic8);
        CHECK(primitive->transparency.priority == 31);
        CHECK(primitive->transparency.thinSheetThicknessMeters == 0.5f);
        return true;
    }

    // M7.9.1c: a schema 8 parent references its texture views as children and
    // decodes to exactly the embedded product.
    bool testReferencedTextureChildrenDecodeIdentically() {
        const auto prepared = preparedFixture();
        CHECK(prepared && prepared->valid());
        const CookedArtifactBlob blob = buildPreparedArtifact(*prepared);
        const CookedArtifactReadResult artifact =
            readCookedArtifact(blob.bytes, blob.artifactHash);
        CHECK(artifact.valid());
        const CookedModelReadResult embedded =
            readCookedModelProduct(*artifact.artifact);
        CHECK(embedded.valid());
        CHECK(!embedded.data->textureViews.empty());
        CHECK(embedded.textureChildren.empty());

        InMemoryArtifactResolver children;
        std::vector<CookedModelTextureChild> references;
        std::vector<CookedArtifactBlob> childBlobs;
        uint64_t payloadBytes = 0;
        for (const CookedModelTextureView& view : embedded.data->textureViews) {
            const CookProduct texture =
                makeCookedTextureProduct(view.manifest, view.payload);
            CHECK(!hasCookErrors(texture.diagnostics));
            const std::string key =
                sha256(std::as_bytes(std::span(view.viewKey)));
            CookedArtifactBlob child = serializeCookedArtifact({
                .assetGuid = view.textureGuid,
                .artifactType = texture.artifactType,
                .artifactSchemaVersion = texture.artifactSchemaVersion,
                .target = artifact.artifact->target,
                .cookKey = key,
                .dependencies = {},
                .sections = texture.sections,
            });
            references.push_back({ key, child.artifactHash });
            children.add(key, child);
            childBlobs.push_back(std::move(child));
            payloadBytes += view.payload.size();
        }
        const CookProduct referenced = makeCookedModelProduct(*embedded.data,
            kReferencedCookedModelSchemaVersion, references);
        CHECK(!hasCookErrors(referenced.diagnostics));
        CHECK(std::ranges::none_of(referenced.sections, [](const CookSection& section) {
            return section.id == kCookedModelTextureViewSection;
        }));
        // Mismatched child counts and children on an embedded schema are rejected.
        CHECK(hasCookErrors(makeCookedModelProduct(*embedded.data,
            kReferencedCookedModelSchemaVersion).diagnostics));
        CHECK(hasCookErrors(makeCookedModelProduct(*embedded.data,
            kCookedModelSchemaVersion, references).diagnostics));

        const CookedArtifactBlob parentBlob = serializeCookedArtifact({
            .assetGuid = artifact.artifact->assetGuid,
            .artifactType = referenced.artifactType,
            .artifactSchemaVersion = referenced.artifactSchemaVersion,
            .target = artifact.artifact->target,
            .cookKey = artifact.artifact->cookKey,
            .dependencies = artifact.artifact->dependencies,
            .sections = referenced.sections,
        });
        // MTR1 holds identity, keys and manifests only: no payload bytes.
        {
            const auto mtr1 = std::ranges::find_if(referenced.sections,
                [](const CookSection& section) {
                    return section.id == kCookedModelTextureReferenceSection;
                });
            CHECK(mtr1 != referenced.sections.end());
            size_t expected = 16;
            for (const CookedModelTextureView& view : embedded.data->textureViews)
                expected += 224 + serializeTextureManifest(view.manifest).size();
            CHECK(mtr1->bytes.size() == expected);
            CHECK(payloadBytes > 0);
        }
        const CookedArtifactReadResult parent =
            readCookedArtifact(parentBlob.bytes, parentBlob.artifactHash);
        CHECK(parent.valid());
        CHECK(parent.artifact->artifactSchemaVersion ==
            kReferencedCookedModelSchemaVersion);

        const CookedModelReadResult decoded =
            readCookedModelProduct(*parent.artifact, &children);
        CHECK(decoded.valid());
        CHECK(*decoded.data == *embedded.data);
        CHECK(decoded.textureChildren == references);
        CHECK(makeCookedModelProduct(*decoded.data).sections ==
            makeCookedModelProduct(*embedded.data).sections);

        const CookedModelReadResult unresolved =
            readCookedModelProduct(*parent.artifact);
        CHECK(!unresolved.valid());
        CHECK(hasMissingTextureChild(unresolved.diagnostics));
        InMemoryArtifactResolver partial;
        for (size_t index = 1; index < references.size(); ++index)
            partial.add(references[index].cookKey, childBlobs[index]);
        const CookedModelReadResult missing =
            readCookedModelProduct(*parent.artifact, &partial);
        CHECK(!missing.valid() && hasMissingTextureChild(missing.diagnostics));
        if (references.size() > 1) {
            InMemoryArtifactResolver swapped;
            for (size_t index = 0; index < references.size(); ++index)
                swapped.add(references[index].cookKey, childBlobs[(index + 1) % childBlobs.size()]);
            const CookedModelReadResult wrong =
                readCookedModelProduct(*parent.artifact, &swapped);
            CHECK(!wrong.valid() && hasMissingTextureChild(wrong.diagnostics));
        }

        // Path-based loads find children in the parent's DDC-layout root.
        TemporaryDirectory temporary;
        const auto write = [](const std::filesystem::path& path,
                               const CookedArtifactBlob& bytes) {
            std::filesystem::create_directories(path.parent_path());
            std::ofstream output(path, std::ios::binary);
            output.write(reinterpret_cast<const char*>(bytes.bytes.data()),
                static_cast<std::streamsize>(bytes.bytes.size()));
        };
        const auto entry = [&](std::string_view key) {
            return temporary.path / "ddc" / std::string(key.substr(0, 2)) /
                (std::string(key.substr(2)) + ".irartifact");
        };
        const std::string parentKey = artifact.artifact->cookKey;
        write(entry(parentKey), parentBlob);
        for (size_t index = 0; index < references.size(); ++index)
            write(entry(references[index].cookKey), childBlobs[index]);
        const auto root = derivedDataRootForArtifactPath(entry(parentKey), parentKey);
        CHECK(root && *root == temporary.path / "ddc");
        CHECK(!derivedDataRootForArtifactPath(temporary.path / "copy.irartifact", parentKey));
        CHECK(!derivedDataRootForArtifactPath(entry(parentKey), references[0].cookKey));
        const DirectoryArtifactResolver directory(*root);
        const CookedArtifactBlob fromDisk = readCookedArtifactBlobFile(entry(parentKey));
        const CookedArtifactReadResult diskParent =
            readCookedArtifact(fromDisk.bytes, fromDisk.artifactHash);
        CHECK(diskParent.valid());
        const CookedModelReadResult diskDecoded =
            readCookedModelProduct(*diskParent.artifact, &directory);
        CHECK(diskDecoded.valid() && *diskDecoded.data == *embedded.data);
        CHECK(!directory.resolve("not-a-key"));
        return true;
    }

    // M7.9.1c.2: a cook that requests child artifacts emits a schema 8 parent
    // whose bytes do not depend on the cache; the DDC path stores the texture
    // children, and a lost child is restored by rebuildPreparedCook.
    bool testChildArtifactCookStoresChildrenAndRecovers() {
        const AssetMetadataReadResult metadataRead = readAssetMetadata(
            fixtureRoot() / "gltf_model_cooker_fixture.gltf.iridium.meta");
        CHECK(metadataRead.metadata.has_value());
        ImporterRegistry registry;
        registry.registerImporter(std::make_shared<GltfModelImporter>());
        const CookTarget target{
            .platform = "windows-x64",
            .profile = "release",
            .qualityPolicy = "reference",
        };
        const PreparedAssetCook embedded = prepareAssetCook(registry, fixtureRoot(),
            "gltf_model_cooker_fixture.gltf", *metadataRead.metadata, target,
            "m3.4-model-v1");
        const auto referenced = std::make_shared<PreparedAssetCook>(prepareAssetCook(
            registry, fixtureRoot(), "gltf_model_cooker_fixture.gltf",
            *metadataRead.metadata, target, withChildArtifacts("m3.4-model-v1")));
        CHECK(embedded.valid() && referenced->valid());
        CHECK(!embedded.context.childArtifacts && referenced->context.childArtifacts);
        CHECK(embedded.cookKey != referenced->cookKey);
        CHECK(withChildArtifacts(referenced->cookerFeatureVersion) ==
            referenced->cookerFeatureVersion);
        CHECK(requestsChildArtifacts(kEditorModelCookFeatureVersion));

        const CookedArtifactBlob embeddedBlob = buildPreparedArtifact(embedded);
        const CookedArtifactReadResult embeddedArtifact =
            readCookedArtifact(embeddedBlob.bytes, embeddedBlob.artifactHash);
        CHECK(embeddedArtifact.valid());
        const CookedModelReadResult expected =
            readCookedModelProduct(*embeddedArtifact.artifact);
        CHECK(expected.valid() && !expected.data->textureViews.empty());

        // Uncached: the single-blob build refuses children; the set build
        // returns them in view order.
        bool refused = false;
        try { (void)buildPreparedArtifact(*referenced); }
        catch (const std::logic_error&) { refused = true; }
        CHECK(refused);
        const PreparedArtifactSet set = buildPreparedArtifactSet(*referenced);
        CHECK(set.children.size() == expected.data->textureViews.size());
        InMemoryArtifactResolver memory;
        for (const auto& [key, blob] : set.children) memory.add(key, blob);
        const CookedArtifactReadResult setParent =
            readCookedArtifact(set.parent.bytes, set.parent.artifactHash);
        CHECK(setParent.valid());
        CHECK(setParent.artifact->artifactSchemaVersion ==
            kReferencedCookedModelSchemaVersion);
        CHECK(setParent.artifact->cookKey == referenced->cookKey);
        const CookedModelReadResult fromSet =
            readCookedModelProduct(*setParent.artifact, &memory);
        CHECK(fromSet.valid() && *fromSet.data == *expected.data);
        for (size_t index = 0; index < set.children.size(); ++index) {
            CHECK(fromSet.textureChildren[index].cookKey == set.children[index].first);
        }

        // Cached: the same parent bytes, with every child stored.
        TemporaryDirectory temporary;
        LocalDerivedDataCache cache(temporary.path / "ddc", *testTasks);
        const DdcRequestResult built = requestPreparedCook(cache, referenced).get();
        CHECK(built.status == DdcRequestStatus::Built && built.blob);
        CHECK(built.blob->artifactHash == set.parent.artifactHash);
        for (const auto& [key, blob] : set.children) {
            const DdcReadResult child = cache.read(key);
            CHECK(child.status == DdcLookupStatus::Hit && child.blob &&
                child.blob->artifactHash == blob.artifactHash);
        }
        const DerivedDataArtifactResolver ddc(cache);
        const auto decodeCached = [&](const CookedArtifactBlob& blob) {
            const CookedArtifactReadResult parent =
                readCookedArtifact(blob.bytes, blob.artifactHash);
            if (!parent.valid()) return CookedModelReadResult{};
            return readCookedModelProduct(*parent.artifact, &ddc);
        };
        CHECK(decodeCached(*built.blob).valid());

        // A lost child fails decoding with the recoverable diagnostic; the
        // rebuild restores it and leaves the parent identical.
        std::filesystem::remove(cache.entryPath(set.children.front().first));
        const DdcRequestResult hit = requestPreparedCook(cache, referenced).get();
        CHECK(hit.status == DdcRequestStatus::CacheHit && hit.blob);
        const CookedModelReadResult broken = decodeCached(*hit.blob);
        CHECK(!broken.valid() && hasMissingTextureChild(broken.diagnostics));
        const DdcRequestResult rebuilt = rebuildPreparedCook(cache, *referenced);
        CHECK(rebuilt.status == DdcRequestStatus::Built && rebuilt.blob);
        CHECK(rebuilt.blob->artifactHash == hit.blob->artifactHash);
        const CookedModelReadResult restored = decodeCached(*rebuilt.blob);
        CHECK(restored.valid() && *restored.data == *expected.data);
        return true;
    }

} // namespace

int main() {
    Iridium::Tasks::TaskSystem tasks(Iridium::Tasks::TaskSystemConfig{
        .workerThreadCount = 4 });
    testTasks = &tasks;
    struct TestCase {
        const char* name;
        bool (*function)();
    };
    const std::vector<TestCase> tests{
        { "bounded async preview compilation", testBoundedAsyncMaterialPreviewCompiler },
        { "live policy inheritance preserves topology", testLivePolicyPrecedenceAndTopologyPreservation },
        { "material override inheritance and cooked routing", testMaterialEditsSurviveSourceChanges },
        { "deterministic artifact", testDeterministicCookAndArtifactRoundTrip },
        { "schema 8 texture children decode identically",
            testReferencedTextureChildrenDecodeIdentically },
        { "child-artifact cook stores children and recovers",
            testChildArtifactCookStoresChildrenAndRecovers },
        { "explicit version-7/schema-6 compatibility",
            testExplicitVersion7Compatibility },
        { "specular anti-aliasing pairs and generates roughness",
            testSpecularAntialiasingPairsAndGeneratesRoughness },
        { "specular anti-aliasing plan skips mismatched UVs",
            testSpecularAntialiasingPlanSkipsMismatchedUvs },
        { "policy recook reuses embedded texture products",
            testPolicyRecookReusesEmbeddedTextureProducts },
        { "primitive material bounds RT parity",
            testPrimitiveMaterialCoverageBoundsAndRtParity },
        { "orientation repair settings and canonical winding",
            testOrientationRepairSettingsAndCanonicalWinding },
        { "subasset identity", testSubassetOrderDoesNotAffectCookAndMissingGuidFails },
        { "malformed accessor", testMalformedAccessorFailsDeterministically },
        { "metadata-only discovery and cancellation",
            testMetadataDiscoveryAvoidsCookDocumentAndCancels },
        { "metadata-only discovery rejects Git LFS pointers",
            testMetadataDiscoveryRejectsUnresolvedGitLfsDependencies },
        { "uniform import scale",
            testUniformImportScaleAffectsAllGeometry },
        { "degenerate authored tangent regeneration",
            testDegenerateAuthoredTangentsAreRegenerated },
        { "warm receipt", testWarmReceiptAvoidsSourceParse },
        { "triangle connected-component contract",
            testTriangleConnectedComponentContract },
        { "opaque triangle optimization contract",
            testOpaqueTriangleOptimizationContract },
        { "closed triangle topology contract",
            testClosedTriangleTopologyContract },
        { "LayeredGlass topology cook resolution",
            testLayeredTopologyCookResolution },
        { "disconnected transparent primitive cook split",
            testDisconnectedTransparentPrimitiveCookSplit },
        { "transparency policy settings/cook/runtime round trip",
            testTransparencyPolicySettingsCookAndRuntimeRoundTrip },
    };
    for (const TestCase& test : tests) {
        if (!test.function()) {
            std::cerr << "FAILED: " << test.name << '\n';
            return 1;
        }
        std::cout << "PASSED: " << test.name << '\n';
    }
    return 0;
}
