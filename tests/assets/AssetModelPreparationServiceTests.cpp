#include "assets/model/AssetModelPreparationService.h"
#include "core/tasks/TaskSystem.h"
#include "assets/thumbnail/AssetThumbnail.h"
#include "utils/Sha256.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

namespace {

    using namespace Iridium;

    // M7R R5b.2: the services run on the engine task system (created in main).
    Tasks::TaskSystem* testTasks = nullptr;

    #define CHECK(condition) \
        do { \
            if (!(condition)) { \
                std::cerr << "  check failed: " #condition \
                    " (line " << __LINE__ << ")\n"; \
                return false; \
            } \
        } while (false)

    struct TemporaryDirectory {
        std::filesystem::path path =
            std::filesystem::temp_directory_path() /
            ("iridium-model-preparation-" +
                createAssetGuidV7().toString());

        TemporaryDirectory() {
            std::filesystem::create_directories(path);
        }

        ~TemporaryDirectory() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    };

    std::vector<PreparedCatalogModel> waitForResults(
        AssetModelPreparationService& service) {
        for (int attempt = 0; attempt < 10'000; ++attempt) {
            std::vector<PreparedCatalogModel> results =
                service.takeResults();
            if (!results.empty()) return results;
            std::this_thread::sleep_for(
                std::chrono::milliseconds(1));
        }
        return {};
    }

    CookTarget editorTarget() {
        return {
            .platform = "windows-x64",
            .profile = "editor",
            .qualityPolicy = "reference",
            .artifactContainerVersion =
                kCookedArtifactContainerVersion,
            .materialSchemaVersion = 2,
        };
    }

    bool preparesCatalogModelAndCoalescesRequests() {
        TemporaryDirectory temporary;
        const std::filesystem::path fixtureRoot =
            std::filesystem::path(PROJECT_ROOT_DIR) /
            "tests" / "assets";
        const std::filesystem::path source =
            temporary.path / "fixture.gltf";
        const std::filesystem::path metadata =
            temporary.path /
                "fixture.gltf.iridium.meta";
        std::filesystem::copy_file(
            fixtureRoot /
                "gltf_model_cooker_fixture.gltf",
            source);
        std::filesystem::copy_file(
            fixtureRoot /
                "gltf_model_cooker_fixture.gltf.iridium.meta",
            metadata);

        const auto guid = AssetGuid::parse(
            "019f9bce-85b8-7100-8203-040506070809");
        CHECK(guid.has_value());
        const AssetCatalogRecord record{
            .guid = *guid,
            .assetType = "iridium.model",
            .assetRoot = "project",
            .sourcePath = "fixture.gltf",
            .metadataPath =
                "fixture.gltf.iridium.meta",
            .status = AssetCatalogStatus::Ready,
        };
        AssetActivityTracker activity;
        AssetModelPreparationService service(*testTasks, temporary.path,
            temporary.path / "ddc",
            editorTarget());
        service.setActivityTracker(&activity);
        CHECK(service.request(record));
        CHECK(!service.request(record));
        CHECK(service.pending(record.guid));

        std::vector<PreparedCatalogModel> results =
            waitForResults(service);
        CHECK(results.size() == 1);
        CHECK(results[0].succeeded);
        CHECK(results[0].artifact);
        CHECK(results[0].product);
        CHECK(results[0].artifact->assetGuid ==
            record.guid);
        CHECK(results[0].product->manifest
            .primitives.size() == 4);
        CHECK(!results[0].product->
            textureViews.empty());
        CHECK(results[0].product->
            textureViews[0].manifest.quality ==
            TextureCompressionQuality::Iteration);
        CHECK(results[0].product->
            textureViews[0].manifest.storageFormat ==
            TextureFormat::BC7_sRGB);
        CHECK(results[0].cpuResidentBytes > 0);
        CHECK(results[0].gpuResidentBytes > 0);
        CHECK(!service.pending(record.guid));
        // M7.9.2b: only a queued request can be prioritized.
        CHECK(!service.prioritize(record.guid));
        CHECK(!service.prioritize(createAssetGuidV7()));
        // Editor status bar: one cook, queued once, finished after the
        // validate stage (a coalesced second request adds nothing).
        {
            const AssetActivitySnapshot snapshot = activity.snapshot();
            CHECK(snapshot.running.empty() && snapshot.queued.empty());
            CHECK(snapshot.recent.size() == 1);
            CHECK(snapshot.recent[0].kind == AssetActivityKind::ModelCook);
            CHECK(snapshot.recent[0].state == AssetActivityState::Succeeded);
            CHECK(snapshot.recent[0].label == "fixture.gltf");
            CHECK(snapshot.recent[0].stage == "validate");
            CHECK(snapshot.recent[0].step == snapshot.recent[0].stepCount);
        }

        const AssetThumbnailPixels modelThumbnail =
            makeAssetThumbnail(
                *results[0].product, record);
        CHECK(modelThumbnail.valid());
        CookedModelProductData splitIdentityProduct =
            *results[0].product;
        CHECK(!splitIdentityProduct.manifest.primitives.empty());
        const AssetGuid sourcePrimitiveGuid =
            splitIdentityProduct.manifest.primitives.front()
                .sourcePrimitiveGuid;
        CHECK(!sourcePrimitiveGuid.isNil());
        splitIdentityProduct.manifest.primitives.front()
            .primitiveGuid = createAssetGuidV7();
        const AssetCatalogRecord sourcePrimitiveRecord{
            .guid = sourcePrimitiveGuid,
            .parentGuid = record.guid,
            .assetType = "iridium.model-primitive",
            .status = AssetCatalogStatus::Ready,
        };
        CHECK(makeAssetThumbnail(
            splitIdentityProduct,
            sourcePrimitiveRecord).valid());
        const AssetCatalogRecord materialRecord{
            .guid = *AssetGuid::parse(
                "019f9bce-85b8-7101-8304-05060708090a"),
            .parentGuid = record.guid,
            .assetType = "iridium.material",
            .status = AssetCatalogStatus::Ready,
        };
        const AssetThumbnailPixels materialThumbnail =
            makeAssetThumbnail(
                *results[0].product,
                materialRecord);
        CHECK(materialThumbnail.valid());
        const AssetCatalogRecord textureRecord{
            .guid = *AssetGuid::parse(
                "019f9bce-85b8-7120-890a-0b0c0d0e0f10"),
            .parentGuid = record.guid,
            .assetType = "iridium.texture",
            .status = AssetCatalogStatus::Ready,
        };
        const AssetThumbnailPixels textureThumbnail =
            makeAssetThumbnail(
                *results[0].product,
                textureRecord);
        CHECK(textureThumbnail.valid());
        CHECK(textureThumbnail.rgba8 ==
            makeAssetThumbnail(
                *results[0].product,
                textureRecord).rgba8);
        CHECK(sha256(modelThumbnail.rgba8) ==
            "d4d04d586f264b245f763ff564779d109679392efabbf2abb0f2515b347f096a");
        CHECK(sha256(materialThumbnail.rgba8) ==
            "a52bbff3b2816ae1f6d5c22a1e9fa4d9733312ad8397907f18544b57f809b56f");
        CHECK(sha256(textureThumbnail.rgba8) ==
            "00b78d40ec46db5692efdf3bd664e94ee506b582a750ed0d7fb7b5f587925e3c");

        const std::string firstCookKey =
            results[0].artifact->cookKey;
        CHECK(service.request(record));
        results = waitForResults(service);
        CHECK(results.size() == 1);
        CHECK(results[0].succeeded);
        CHECK(results[0].artifact->cookKey ==
            firstCookKey);

        // M7.9.1c: the editor cooks schema 8 parents whose texture views are
        // DDC children; losing them is recovered by cooking again.
        CHECK(results[0].artifact->artifactSchemaVersion ==
            kReferencedCookedModelSchemaVersion);
        const auto referenceSection = std::ranges::find_if(
            results[0].artifact->sections, [](const CookSection& section) {
                return section.id == kCookedModelTextureReferenceSection;
            });
        CHECK(referenceSection != results[0].artifact->sections.end());
        std::vector<CookDiagnostic> referenceDiagnostics;
        const auto references = readModelTextureReferences(
            referenceSection->bytes, referenceDiagnostics);
        CHECK(references && !references->empty());
        const auto childPath = [&](const std::string& key) {
            return temporary.path / "ddc" / key.substr(0, 2) /
                (key.substr(2) + ".irartifact");
        };
        const CookedModelProductData firstProduct = *results[0].product;
        for (const CookedModelTextureReference& reference : *references) {
            CHECK(std::filesystem::remove(childPath(reference.child.cookKey)));
        }
        CHECK(service.request(record));
        results = waitForResults(service);
        CHECK(results.size() == 1);
        if (!results[0].succeeded) std::cerr << results[0].diagnostic << std::endl;
        CHECK(results[0].succeeded);
        CHECK(results[0].artifact->cookKey == firstCookKey);
        CHECK(*results[0].product == firstProduct);
        for (const CookedModelTextureReference& reference : *references) {
            CHECK(std::filesystem::is_regular_file(
                childPath(reference.child.cookKey)));
        }
        return true;
    }

    // The activity bar's Cancel: a queued or running model cook ends as a
    // cancelled result and a Cancelled activity.
    bool cancelsModelCook() {
        TemporaryDirectory temporary;
        const std::filesystem::path fixtureRoot =
            std::filesystem::path(PROJECT_ROOT_DIR) / "tests" / "assets";
        std::filesystem::copy_file(fixtureRoot / "gltf_model_cooker_fixture.gltf",
            temporary.path / "fixture.gltf");
        std::filesystem::copy_file(
            fixtureRoot / "gltf_model_cooker_fixture.gltf.iridium.meta",
            temporary.path / "fixture.gltf.iridium.meta");
        const auto guid = AssetGuid::parse("019f9bce-85b8-7100-8203-040506070809");
        CHECK(guid.has_value());
        const AssetCatalogRecord record{
            .guid = *guid,
            .assetType = "iridium.model",
            .assetRoot = "project",
            .sourcePath = "fixture.gltf",
            .metadataPath = "fixture.gltf.iridium.meta",
            .status = AssetCatalogStatus::Ready,
        };
        AssetActivityTracker activity;
        AssetModelPreparationService service(*testTasks, temporary.path,
            temporary.path / "ddc", editorTarget());
        service.setActivityTracker(&activity);
        CHECK(!service.cancel(record.guid));   // nothing pending
        CHECK(service.request(record));
        // The request is queued or already preparing: its activity is
        // cancellable either way.
        uint64_t id = 0;
        {
            const AssetActivitySnapshot snapshot = activity.snapshot();
            for (const AssetActivity& entry : snapshot.queued) id = entry.id;
            for (const AssetActivity& entry : snapshot.running) id = entry.id;
        }
        // The fixture cooks quickly, so the cancel may arrive after the cook
        // finished; the result says which happened, and both are consistent.
        if (id != 0) (void)activity.requestCancel(id);
        const std::vector<PreparedCatalogModel> results = waitForResults(service);
        CHECK(results.size() == 1);
        CHECK(!service.pending(record.guid));
        const AssetActivitySnapshot snapshot = activity.snapshot();
        CHECK(snapshot.running.empty() && snapshot.queued.empty());
        CHECK(snapshot.recent.size() == 1);
        if (results[0].cancelled) {
            CHECK(!results[0].succeeded);
            CHECK(!results[0].artifact && !results[0].product);
            CHECK(results[0].diagnostic.find("cancelled") != std::string::npos);
            CHECK(snapshot.recent[0].state == AssetActivityState::Cancelled);
        }
        else {
            std::cout << "  the cook finished before the cancel\n";
            CHECK(results[0].succeeded && !results[0].cancelled);
        }
        return true;
    }

    bool rejectsChangedCatalogIdentity() {
        TemporaryDirectory temporary;
        const std::filesystem::path fixtureRoot =
            std::filesystem::path(PROJECT_ROOT_DIR) /
            "tests" / "assets";
        std::filesystem::copy_file(
            fixtureRoot /
                "gltf_model_cooker_fixture.gltf",
            temporary.path / "fixture.gltf");
        std::filesystem::copy_file(
            fixtureRoot /
                "gltf_model_cooker_fixture.gltf.iridium.meta",
            temporary.path /
                "fixture.gltf.iridium.meta");
        const AssetGuid differentGuid =
            createAssetGuidV7();
        AssetModelPreparationService service(*testTasks, temporary.path,
            temporary.path / "ddc",
            editorTarget());
        CHECK(service.request({
            .guid = differentGuid,
            .assetType = "iridium.model",
            .assetRoot = "project",
            .sourcePath = "fixture.gltf",
            .metadataPath =
                "fixture.gltf.iridium.meta",
            .status = AssetCatalogStatus::Ready,
        }));
        const std::vector<PreparedCatalogModel> results =
            waitForResults(service);
        CHECK(results.size() == 1);
        CHECK(!results[0].succeeded);
        CHECK(results[0].assetGuid == differentGuid);
        CHECK(results[0].diagnostic.find(
            "changed identity") != std::string::npos);
        return true;
    }

} // namespace

int main() {
    Iridium::Tasks::TaskSystem tasks(Iridium::Tasks::TaskSystemConfig{
        .workerThreadCount = 4 });
    testTasks = &tasks;
    struct Test {
        const char* name;
        bool (*function)();
    };
    const std::vector<Test> tests{
        { "prepare and coalesce",
            preparesCatalogModelAndCoalescesRequests },
        { "cancel a model cook", cancelsModelCook },
        { "identity mismatch rejection",
            rejectsChangedCatalogIdentity },
    };
    size_t failures = 0;
    for (const Test& test : tests) {
        try {
            const bool passed =
                test.function();
            std::cout << (passed ? "[PASS] " : "[FAIL] ")
                << test.name << '\n';
            if (!passed) ++failures;
        }
        catch (const std::exception& exception) {
            std::cerr << "[FAIL] " << test.name << ": "
                << exception.what() << '\n';
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}
