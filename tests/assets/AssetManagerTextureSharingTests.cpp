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
                    manager.streamTextures({ .bytes = 1, .cpuMilliseconds = 1000.0 });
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
            const TextureStreamingTick idle = manager.streamTextures({});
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

    // A revision of the fixture under `cookKey` whose first `edits` views
    // have new content.
    std::pair<std::shared_ptr<const CookedArtifact>, std::shared_ptr<const CookedModelProductData>>
        revision(const CookedFixture& fixture, char cookKey, size_t edits, unsigned char salt) {
        auto artifact = std::make_shared<CookedArtifact>(fixture.artifact);
        artifact->cookKey = std::string(64, cookKey);
        auto product = std::make_shared<CookedModelProductData>(fixture.product);
        for (size_t index = 0; index < edits; ++index) {
            CookedModelTextureView& view = product->textureViews.at(index);
            view.payload.front() = static_cast<std::byte>(
                static_cast<unsigned char>(view.payload.front()) ^ salt);
            view.viewKey = calculateModelTextureViewKey(view);
        }
        return { artifact, product };
    }

    // M7.9.3d: a resident model shows its previous revision until every new
    // texture of the next one is resident and (M7.9.3d.2) its geometry is
    // converted and uploaded, then swaps in a later tick.
    bool testStagedRevisionsSwapAfterTheirTextures() {
        std::optional<CookedFixture> fixture = cookFixture(64);
        CHECK(fixture);
        const size_t views = fixture->product.textureViews.size();
        CHECK(views >= 1);
        FakeRenderBackend backend;
        const auto allocations = [&] { return backend.count(BackendCall::Kind::AllocateTexture); };
        const auto frees = [&] { return backend.count(BackendCall::Kind::FreeTexture); };
        const auto arenas = [&] { return backend.count(BackendCall::Kind::AllocateGeometryArena); };
        const auto freedArenas = [&] { return backend.count(BackendCall::Kind::FreeGeometryArena); };
        constexpr size_t kFallbacks = 3;
        constexpr TextureStreamingBudget kUnlimited{ .bytes = ~0ull, .cpuMilliseconds = 1.0e9 };
        {
            AssetManager manager(&backend);
            const std::shared_ptr<ModelAsset> model =
                manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact);
            CHECK(model);
            const std::string residentKey = model->artifactCookKey;

            // Every view changed: nothing uploads when staged; one tick
            // uploads them and the geometry with the old revision still
            // resident; the next tick swaps, uploading only materials and
            // fallbacks.
            {
                const auto [artifact, product] = revision(*fixture, 'c', views, 0x5au);
                const size_t before = allocations();
                const size_t arenasBefore = arenas();
                CHECK(manager.stageSelfContainedModelRevision(artifact, product) == model);
                CHECK(manager.pendingStagedRevisions() == 1);
                CHECK(allocations() == before);
                CHECK(arenas() == arenasBefore);
                const TextureStreamingTick upload = manager.streamTextures(kUnlimited);
                CHECK(upload.stagedTextures == views);
                CHECK(upload.stagedGeometries == 1);
                CHECK(arenas() == arenasBefore + 1);
                CHECK(upload.revisionsSwapped == 0);
                CHECK(upload.pendingRevisions == 1);
                CHECK(model->artifactCookKey == residentKey);
                CHECK(allocations() == before + views);
                const size_t freesBefore = frees();
                const size_t freedArenasBefore = freedArenas();
                const TextureStreamingTick swap = manager.streamTextures(kUnlimited);
                CHECK(swap.revisionsSwapped == 1);
                CHECK(swap.stagedTextures == 0 && swap.stagedGeometries == 0);
                CHECK(arenas() == arenasBefore + 1);
                CHECK(freedArenas() == freedArenasBefore + 1);
                CHECK(swap.pendingRevisions == 0);
                CHECK(model->artifactCookKey == artifact->cookKey);
                // The swap allocates only the per-model fallbacks; the old
                // fallbacks and views go.
                CHECK(allocations() == before + views + kFallbacks);
                CHECK(frees() == freesBefore + kFallbacks + views);
            }

            // One budget: staged textures, then the staged geometry, go
            // before progressive levels.
            {
                FakeRenderBackend streaming;
                AssetManager progressive(&streaming);
                progressive.setProgressiveTexturePublication(true, 1u);
                const std::shared_ptr<ModelAsset> streamed =
                    progressive.loadSelfContainedModelFromCookedArtifact(fixture->artifact);
                CHECK(progressive.pendingTextureStreams() == views);
                const auto [artifact, product] = revision(*fixture, 'd', views, 0x33u);
                (void)progressive.stageSelfContainedModelRevision(artifact, product);
                const TextureStreamingTick staged = progressive.streamTextures({ .bytes = 1 });
                CHECK(staged.stagedTextures == 1 && staged.levelsUploaded == 0);
                const TextureStreamingTick second = progressive.streamTextures({ .bytes = 1 });
                if (views == 1) {
                    CHECK(second.stagedGeometries == 1 && second.levelsUploaded == 0);
                    // The swap releases the old view and its stream.
                    const TextureStreamingTick third = progressive.streamTextures({ .bytes = 1 });
                    CHECK(third.revisionsSwapped == 1);
                    CHECK(streamed->artifactCookKey == artifact->cookKey);
                    CHECK(progressive.pendingTextureStreams() == 0);
                    CHECK(third.levelsUploaded == 0);
                } else {
                    CHECK(second.stagedTextures == 1 && second.levelsUploaded == 0);
                }
            }

            // A newer revision supersedes a staging one, whose uploaded
            // textures and geometry are freed.
            {
                const auto [older, olderProduct] = revision(*fixture, 'e', 1, 0x11u);
                const auto [newer, newerProduct] = revision(*fixture, 'f', 1, 0x22u);
                (void)manager.stageSelfContainedModelRevision(older, olderProduct);
                CHECK(manager.streamTextures(kUnlimited).stagedTextures == 1);
                const size_t freesBefore = frees();
                const size_t freedArenasBefore = freedArenas();
                (void)manager.stageSelfContainedModelRevision(newer, newerProduct);
                CHECK(frees() == freesBefore + 1);
                CHECK(freedArenas() == freedArenasBefore + 1);
                CHECK(manager.pendingStagedRevisions() == 1);
                CHECK(manager.streamTextures(kUnlimited).stagedTextures == 1);
                CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 1);
                CHECK(model->artifactCookKey == newer->cookKey);
            }

            // Staging the resident revision again cancels a staging one.
            {
                const std::string resident = model->artifactCookKey;
                const auto [artifact, product] = revision(*fixture, 'g', 1, 0x44u);
                (void)manager.stageSelfContainedModelRevision(artifact, product);
                CHECK(manager.streamTextures(kUnlimited).stagedTextures == 1);
                auto same = std::make_shared<CookedArtifact>(fixture->artifact);
                same->cookKey = resident;
                const size_t freesBefore = frees();
                (void)manager.stageSelfContainedModelRevision(same,
                    std::make_shared<const CookedModelProductData>(fixture->product));
                CHECK(manager.pendingStagedRevisions() == 0);
                CHECK(frees() == freesBefore + 1);
                CHECK(model->artifactCookKey == resident);
            }

            // A revision with no new textures stages only its geometry.
            {
                const std::string resident = model->artifactCookKey;
                const auto [current, currentProduct] = revision(*fixture, 'f', 1, 0x22u);
                CHECK(resident == current->cookKey);
                auto rekeyed = std::make_shared<CookedArtifact>(*current);
                rekeyed->cookKey = std::string(64, 'h');
                const size_t before = allocations();
                (void)manager.stageSelfContainedModelRevision(rekeyed, currentProduct);
                CHECK(manager.pendingStagedRevisions() == 1);
                const TextureStreamingTick geometry = manager.streamTextures(kUnlimited);
                CHECK(geometry.stagedTextures == 0 && geometry.stagedGeometries == 1);
                CHECK(model->artifactCookKey == resident);
                CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 1);
                CHECK(model->artifactCookKey == rekeyed->cookKey);
                CHECK(allocations() == before + kFallbacks);
            }

            // Left staging at teardown.
            const auto [artifact, product] = revision(*fixture, 'i', 1, 0x66u);
            (void)manager.stageSelfContainedModelRevision(artifact, product);
            CHECK(manager.streamTextures(kUnlimited).stagedTextures == 1);
            CHECK(manager.takeStagedRevisionFailures().empty());
        }
        CHECK(allocations() == frees());
        CHECK(arenas() == freedArenas());
        return true;
    }

    // M7.9.3d: the bytes a publication uploads in its own tick.
    bool testModelUploadEstimate() {
        std::optional<CookedFixture> fixture = cookFixture(64);
        CHECK(fixture);
        const ModelUploadEstimate estimate = estimateModelUpload(fixture->product, 1u);
        uint64_t textures = 0;
        for (const CookedModelTextureView& view : fixture->product.textureViews)
            textures += view.payload.size();
        CHECK(estimate.textureBytes == textures);
        CHECK(estimate.geometryBytes > 0);
        // A 1-texel tail is each 64x32 chain's last level.
        CHECK(estimate.textureTailBytes > 0 && estimate.textureTailBytes < textures);
        CHECK(estimate.firstPublicationBytes(false) == estimate.geometryBytes + textures);
        CHECK(estimate.firstPublicationBytes(true) ==
            estimate.geometryBytes + estimate.textureTailBytes);
        // Loaded progressively, the publishing upload is the tails plus the
        // per-model fallbacks a full load also uploads.
        FakeRenderBackend full;
        {
            AssetManager manager(&full);
            CHECK(manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact));
        }
        const uint64_t fallbackBytes = full.textureBytes - textures;
        FakeRenderBackend backend;
        AssetManager manager(&backend);
        manager.setProgressiveTexturePublication(true, 1u);
        CHECK(manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact));
        CHECK(backend.textureBytes == estimate.textureTailBytes + fallbackBytes);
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
    run(testStagedRevisionsSwapAfterTheirTextures(),
        "Staged revisions swap after their textures");
    run(testModelUploadEstimate(), "Model upload estimate");
    return passed ? 0 : 1;
}
