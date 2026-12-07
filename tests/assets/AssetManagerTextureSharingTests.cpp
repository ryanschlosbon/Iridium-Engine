// M7.9.3b: cooked-model textures are shared by content and sampler across
// loaded revisions. A revision that keeps a texture view reuses it; one that
// changes a view uploads only that view; the last release frees it.
// M7.9.3c: a progressive first publication uploads each texture's mip tail
// and streams finer levels coarse to fine until every byte is resident.
#include "../qualification/FakeRenderBackend.h"

#include "assets/AssetManager.h"
#include "assets/AssetMetadata.h"
#include "assets/cooker/AssetCooker.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/model/GltfModelImporter.h"
#include "assets/model/ModelProduct.h"
#include "assets/texture/TextureProduct.h"
#include "core/types/TextureTypes.h"

#include <algorithm>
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

    std::optional<CookedFixture> cookFixture(uint32_t mipChainWidth = 0) {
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
        CookProduct product = prepared.importer->cook(prepared.source,
            prepared.settings, prepared.target, prepared.context);
        if (mipChainWidth != 0) {
            // M7.9.3c: the fixture's 1x1 images have no levels to stream;
            // give every view a full chain (in its own format) from
            // mipChainWidth x mipChainWidth/2 and re-encode the product.
            CookedArtifactBlob plain = serializeCookedArtifact({
                .assetGuid = prepared.assetGuid,
                .artifactType = product.artifactType,
                .artifactSchemaVersion = product.artifactSchemaVersion,
                .target = prepared.target,
                .cookKey = std::string(64, 'a'),
                .sections = product.sections,
            });
            CookedArtifactReadResult read = readCookedArtifact(plain.bytes, plain.artifactHash);
            if (!read.valid()) return std::nullopt;
            CookedModelReadResult data = readCookedModelProduct(*read.artifact);
            if (!data.valid()) return std::nullopt;
            for (CookedModelTextureView& view : data.data->textureViews) {
                CookedTextureManifest& manifest = view.manifest;
                manifest.width = mipChainWidth;
                manifest.height = mipChainWidth / 2;
                manifest.mips.clear();
                uint64_t offset = 0;
                for (uint32_t width = manifest.width, height = manifest.height;;
                    width = std::max(1u, width / 2), height = std::max(1u, height / 2)) {
                    const uint64_t size = textureMipDataSize(manifest.storageFormat, width, height);
                    manifest.mips.push_back({ width, height, offset, size });
                    offset += size;
                    if (width == 1 && height == 1) break;
                }
                view.payload.assign(static_cast<size_t>(offset), std::byte{ 0x7f });
                view.viewKey = calculateModelTextureViewKey(view);
            }
            product = makeCookedModelProduct(*data.data);
            if (hasCookErrors(product.diagnostics)) {
                for (const CookDiagnostic& diagnostic : product.diagnostics)
                    std::cerr << "  " << diagnostic.code << ": " << diagnostic.message << '\n';
                return std::nullopt;
            }
        }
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

    bool testProgressivePublicationStreamsEveryLevel() {
        std::optional<CookedFixture> fixture = cookFixture(64);
        CHECK(fixture);
        uint64_t fullBytes = 0;
        {
            FakeRenderBackend backend;
            AssetManager manager(&backend);
            CHECK(manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact));
            CHECK(manager.pendingTextureStreams() == 0);
            fullBytes = backend.textureBytes;
        }
        FakeRenderBackend backend;
        {
            AssetManager manager(&backend);
            // A one-texel tail streams every level above the last.
            manager.setProgressiveTexturePublication(true, 1u);
            CHECK(manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact));
            const size_t streams = manager.pendingTextureStreams();
            CHECK(streams >= 1);
            CHECK(backend.textureBytes < fullBytes);
            const size_t allocations = backend.count(BackendCall::Kind::AllocateTexture);

            // A one-byte budget still uploads one level per tick.
            uint32_t ticks = 0;
            size_t completed = 0;
            uint32_t previousLevel = UINT32_MAX;
            while (manager.pendingTextureStreams() != 0) {
                CHECK(++ticks < 1024u);
                const TextureStreamingTick tick =
                    manager.streamTextureLevels({ .bytes = 1, .cpuMilliseconds = 1000.0 });
                CHECK(tick.levelsUploaded == 1);
                CHECK(tick.failed == 0);
                CHECK(tick.pendingTextures == manager.pendingTextureStreams());
                completed += tick.texturesCompleted;
                // Coarse to fine across every texture.
                CHECK(backend.calls.back().kind == BackendCall::Kind::UploadTextureLevels);
                const uint32_t level = backend.calls.back().detail;
                CHECK(level <= previousLevel);
                previousLevel = level;
            }
            CHECK(completed == streams);
            CHECK(previousLevel == 0);
            CHECK(backend.count(BackendCall::Kind::UploadTextureLevels) == ticks);
            CHECK(backend.textureBytes == fullBytes);
            CHECK(backend.count(BackendCall::Kind::AllocateTexture) == allocations);
            const TextureStreamingTick idle = manager.streamTextureLevels({});
            CHECK(idle.levelsUploaded == 0 && idle.pendingTextures == 0);

            // A manager released mid-stream frees its streaming textures.
            AssetManager second(&backend);
            second.setProgressiveTexturePublication(true, 1u);
            CHECK(second.loadSelfContainedModelFromCookedArtifact(fixture->artifact));
            CHECK(second.pendingTextureStreams() == streams);
        }
        CHECK(backend.count(BackendCall::Kind::AllocateTexture) ==
            backend.count(BackendCall::Kind::FreeTexture));
        return true;
    }

} // namespace

int main() {
    bool passed = true;
    const auto run = [&passed](bool result, const char* name) {
        std::cout << (result ? "[PASS] " : "[FAIL] ") << name << '\n';
        passed = passed && result;
    };
    run(testRevisionsShareUnchangedTextures(), "Revisions share unchanged textures");
    run(testProgressivePublicationStreamsEveryLevel(),
        "Progressive publication streams every level");
    return passed ? 0 : 1;
}
