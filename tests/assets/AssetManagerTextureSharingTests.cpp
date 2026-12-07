// M7.9.3b: cooked-model textures are shared by content and sampler across
// loaded revisions. A revision that keeps a texture view reuses it; one that
// changes a view uploads only that view; the last release frees it.
#include "../qualification/FakeRenderBackend.h"

#include "assets/AssetManager.h"
#include "assets/AssetMetadata.h"
#include "assets/cooker/AssetCooker.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/model/GltfModelImporter.h"
#include "assets/model/ModelProduct.h"

#include <cstddef>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "  check failed: " #condition " (" << __FILE__ << ':' \
                      << __LINE__ << ")\n";                                    \
            return false;                                                      \
        }                                                                      \
    } while (false)

namespace {

    using namespace Iridium;
    using IridiumTest::BackendCall;
    using IridiumTest::FakeRenderBackend;

    struct CookedFixture {
        CookedArtifact artifact;
        CookedModelProductData product;
    };

    std::optional<CookedFixture> cookFixture() {
        const std::filesystem::path root =
            std::filesystem::path(PROJECT_ROOT_DIR) / "tests" / "assets";
        const auto metadata = readAssetMetadata(
            root / "gltf_model_cooker_fixture.gltf.iridium.meta");
        if (!metadata.metadata) return std::nullopt;
        ImporterRegistry registry;
        registry.registerImporter(std::make_shared<GltfModelImporter>());
        const PreparedAssetCook prepared = prepareAssetCook(registry, root,
            "gltf_model_cooker_fixture.gltf", *metadata.metadata, {
                .platform = "windows-x64",
                .profile = "release",
                .qualityPolicy = "reference",
            }, "m3.4-model-v1");
        if (!prepared.valid()) return std::nullopt;
        const CookProduct product = prepared.importer->cook(prepared.source,
            prepared.settings, prepared.target, prepared.context);
        const CookedArtifactBlob blob = serializeCookedArtifact({
            .assetGuid = prepared.assetGuid,
            .artifactType = product.artifactType,
            .artifactSchemaVersion = product.artifactSchemaVersion,
            .target = prepared.target,
            .cookKey = std::string(64, 'a'),
            .sections = product.sections,
        });
        CookedArtifactReadResult artifact = readCookedArtifact(blob.bytes, blob.artifactHash);
        if (!artifact.valid()) return std::nullopt;
        CookedModelReadResult decoded = readCookedModelProduct(*artifact.artifact);
        if (!decoded.valid()) return std::nullopt;
        return CookedFixture{ std::move(*artifact.artifact), std::move(*decoded.data) };
    }

    bool testRevisionsShareUnchangedTextures() {
        std::optional<CookedFixture> fixture = cookFixture();
        CHECK(fixture);
        CHECK(!fixture->product.textureViews.empty());
        FakeRenderBackend backend;
        constexpr size_t kFallbacks = 3;
        const auto allocations = [&] { return backend.count(BackendCall::Kind::AllocateTexture); };
        const auto frees = [&] { return backend.count(BackendCall::Kind::FreeTexture); };
        {
            AssetManager manager(&backend);
            // With nothing cached, replace loads.
            const std::shared_ptr<ModelAsset> model =
                manager.replaceSelfContainedModelFromCookedProduct(
                    fixture->artifact, fixture->product);
            CHECK(model);
            const size_t viewTextures = allocations() - kFallbacks;
            CHECK(viewTextures >= 1);
            CHECK(frees() == 0);

            // Same content under a new cook key: only the per-model fallbacks
            // are new; every view is reused.
            CookedArtifact unchanged = fixture->artifact;
            unchanged.cookKey = std::string(64, 'b');
            const std::shared_ptr<ModelAsset> second =
                manager.replaceSelfContainedModelFromCookedProduct(unchanged, fixture->product);
            CHECK(second == model);
            CHECK(model->artifactCookKey == unchanged.cookKey);
            CHECK(allocations() == kFallbacks + viewTextures + kFallbacks);
            CHECK(frees() == kFallbacks);

            // One view's payload changes: that view alone is uploaded and the
            // old one is freed once no revision binds it.
            CookedModelProductData edited = fixture->product;
            CookedModelTextureView& view = edited.textureViews.front();
            view.payload.front() = static_cast<std::byte>(
                static_cast<unsigned char>(view.payload.front()) ^ 0x5au);
            view.viewKey = calculateModelTextureViewKey(view);
            CookedArtifact changed = fixture->artifact;
            changed.cookKey = std::string(64, 'c');
            (void)manager.replaceSelfContainedModelFromCookedProduct(changed, edited);
            CHECK(allocations() == 3 * kFallbacks + viewTextures + 1);
            CHECK(frees() == 2 * kFallbacks + 1);
        }
        // The manager frees everything still resident, once.
        CHECK(allocations() == frees());
        return true;
    }

} // namespace

int main() {
    const bool passed = testRevisionsShareUnchangedTextures();
    std::cout << (passed ? "[PASS] " : "[FAIL] ")
              << "Revisions share unchanged textures\n";
    return passed ? 0 : 1;
}
