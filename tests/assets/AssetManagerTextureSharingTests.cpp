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
#include <array>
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
        revision(const CookedFixture& fixture, char cookKey, size_t edits, unsigned char salt,
            bool keepGeometry = false) {
        auto artifact = std::make_shared<CookedArtifact>(fixture.artifact);
        artifact->cookKey = std::string(64, cookKey);
        // M7.9.4b: without recorded checksums the revision's geometry
        // identity is unknown, so it stages its own arena; keepGeometry
        // keeps them (the resident geometry, unchanged).
        if (!keepGeometry) {
            for (CookSection& section : artifact->sections) section.checksum.clear();
        }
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
            const uint64_t geometryBytesBefore = backend.geometryBytes;
            const std::shared_ptr<ModelAsset> model =
                manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact);
            CHECK(model);
            const uint64_t fullGeometryBytes = backend.geometryBytes - geometryBytesBefore;
            CHECK(fullGeometryBytes > 0);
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
                const uint64_t geometryBytesBefore = backend.geometryBytes;
                const TextureStreamingTick upload = manager.streamTextures(kUnlimited);
                CHECK(upload.stagedTextures == views);
                CHECK(upload.stagedGeometries == 1);
                CHECK(upload.stagedGeometryParts >= 1);
                CHECK(arenas() == arenasBefore + 1);
                // The parts add up to the arena a synchronous load uploads.
                CHECK(backend.geometryBytes - geometryBytesBefore == fullGeometryBytes);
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

            // One budget: staged textures, then the staged geometry (one
            // part per tick here), go before progressive levels.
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
                    CHECK(second.stagedGeometryParts == 1 && second.levelsUploaded == 0);
                    uint32_t ticks = 1;
                    for (TextureStreamingTick part = second; part.stagedGeometries == 0; ++ticks) {
                        CHECK(ticks < 8);
                        part = progressive.streamTextures({ .bytes = 1 });
                        CHECK(part.stagedGeometryParts == 1 && part.levelsUploaded == 0);
                        CHECK(part.revisionsSwapped == 0);
                    }
                    CHECK(streamed->artifactCookKey != artifact->cookKey);
                    // The swap releases the old view and its stream.
                    const TextureStreamingTick swap = progressive.streamTextures({ .bytes = 1 });
                    CHECK(swap.revisionsSwapped == 1);
                    CHECK(streamed->artifactCookKey == artifact->cookKey);
                    CHECK(progressive.pendingTextureStreams() == 0);
                    CHECK(swap.levelsUploaded == 0);
                } else {
                    CHECK(second.stagedTextures == 1 && second.levelsUploaded == 0);
                }
            }

            // M7.9.3e: an arena larger than a part uploads over several
            // ticks, a part each, and the model swaps after the last.
            {
                // The resident revision's content under a new key: no texture
                // to stage.
                const auto [artifact, product] = revision(*fixture, 'p', views, 0x5au);
                (void)manager.stageSelfContainedModelRevision(artifact, product);
                constexpr TextureStreamingBudget kPart{ .bytes = 1, .cpuMilliseconds = 1.0e9,
                    .geometryPartBytes = 64 };
                const uint64_t geometryBytesBefore = backend.geometryBytes;
                const size_t partsBefore = backend.count(BackendCall::Kind::UploadGeometryArenaBytes);
                uint32_t ticks = 0;
                for (bool uploaded = false; !uploaded; ++ticks) {
                    CHECK(ticks < 100000);
                    const TextureStreamingTick part = manager.streamTextures(kPart);
                    CHECK(part.stagedGeometryParts == 1 && part.revisionsSwapped == 0);
                    CHECK(model->artifactCookKey != artifact->cookKey);
                    uploaded = part.stagedGeometries == 1;
                }
                CHECK(ticks >= fullGeometryBytes / 64);
                CHECK(backend.count(BackendCall::Kind::UploadGeometryArenaBytes) - partsBefore == ticks);
                CHECK(backend.geometryBytes - geometryBytesBefore == fullGeometryBytes);
                CHECK(manager.streamTextures(kPart).revisionsSwapped == 1);
                CHECK(model->artifactCookKey == artifact->cookKey);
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

    // M7.9.3e: a model that is not resident stages too: nothing is
    // published until its geometry (and, loading in full, its textures) has
    // uploaded; then it appears in one tick.
    bool testStagedFirstPublication() {
        std::optional<CookedFixture> fixture = cookFixture(64);
        CHECK(fixture);
        const size_t views = fixture->product.textureViews.size();
        constexpr size_t kFallbacks = 3;
        constexpr TextureStreamingBudget kUnlimited{ .bytes = ~0ull, .cpuMilliseconds = 1.0e9 };
        const auto artifact = std::make_shared<const CookedArtifact>(fixture->artifact);
        const auto product = std::make_shared<const CookedModelProductData>(fixture->product);
        const AssetGuid guid = artifact->assetGuid;

        // Full load: textures and geometry stage, then the model publishes
        // with only its fallbacks to allocate.
        FakeRenderBackend synchronous;
        {
            AssetManager manager(&synchronous);
            CHECK(manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact));
        }
        FakeRenderBackend backend;
        const auto allocations = [&] { return backend.count(BackendCall::Kind::AllocateTexture); };
        {
            AssetManager manager(&backend);
            CHECK(manager.stageSelfContainedModelRevision(artifact, product) == nullptr);
            CHECK(manager.findCookedModel(guid) == nullptr);
            CHECK(manager.isRevisionStaged(guid, artifact->cookKey));
            CHECK(allocations() == 0);
            const TextureStreamingTick upload = manager.streamTextures(kUnlimited);
            CHECK(upload.stagedTextures == views && upload.stagedGeometries == 1);
            CHECK(manager.findCookedModel(guid) == nullptr);
            const TextureStreamingTick publish = manager.streamTextures(kUnlimited);
            CHECK(publish.revisionsSwapped == 1 && publish.pendingRevisions == 0);
            const std::shared_ptr<ModelAsset> model = manager.findCookedModel(guid);
            CHECK(model && model->artifactCookKey == artifact->cookKey);
            CHECK(allocations() == views + kFallbacks);
            // The same bytes as a synchronous load, in a different order.
            CHECK(backend.textureBytes == synchronous.textureBytes);
            CHECK(backend.geometryBytes == synchronous.geometryBytes);
            CHECK(manager.takeStagedRevisionFailures().empty());
        }
        CHECK(backend.count(BackendCall::Kind::FreeTexture) == allocations());

        // Progressive: only the geometry stages; the textures' tails publish
        // with the model and the rest streams.
        {
            FakeRenderBackend streaming;
            AssetManager manager(&streaming);
            manager.setProgressiveTexturePublication(true, 1u);
            CHECK(manager.stageSelfContainedModelRevision(artifact, product) == nullptr);
            const TextureStreamingTick upload = manager.streamTextures(kUnlimited);
            CHECK(upload.stagedTextures == 0 && upload.stagedGeometries == 1);
            CHECK(streaming.count(BackendCall::Kind::AllocateTexture) == 0);
            CHECK(manager.streamTextures({ .bytes = 1 }).revisionsSwapped == 1);
            CHECK(manager.findCookedModel(guid));
            CHECK(manager.pendingTextureStreams() == views);
        }

        // A newer revision of a staging first publication replaces it, and a
        // synchronous load cancels it; neither leaks the staged arena.
        {
            FakeRenderBackend replaced;
            {
                AssetManager manager(&replaced);
                const auto [newer, newerProduct] = revision(*fixture, 'q', 1, 0x5au);
                (void)manager.stageSelfContainedModelRevision(artifact, product);
                CHECK(manager.streamTextures(kUnlimited).stagedGeometries == 1);
                CHECK(manager.stageSelfContainedModelRevision(newer, newerProduct) == nullptr);
                CHECK(replaced.count(BackendCall::Kind::FreeGeometryArena) == 1);
                CHECK(manager.pendingStagedRevisions() == 1);
                CHECK(manager.streamTextures(kUnlimited).stagedGeometries == 1);
                CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 1);
                CHECK(manager.findCookedModel(guid)->artifactCookKey == newer->cookKey);

                const auto [later, laterProduct] = revision(*fixture, 'r', 1, 0x6bu);
                (void)manager.stageSelfContainedModelRevision(later, laterProduct);
                CHECK(manager.replaceSelfContainedModelFromCookedProduct(*artifact, *product));
                CHECK(manager.pendingStagedRevisions() == 0);
                CHECK(manager.findCookedModel(guid)->artifactCookKey == artifact->cookKey);
            }
            CHECK(replaced.count(BackendCall::Kind::AllocateGeometryArena) ==
                replaced.count(BackendCall::Kind::FreeGeometryArena));
            CHECK(replaced.count(BackendCall::Kind::AllocateTexture) ==
                replaced.count(BackendCall::Kind::FreeTexture));
        }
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
        uint64_t largest = 0;
        for (const CookedModelTextureView& view : fixture->product.textureViews)
            largest = std::max<uint64_t>(largest, view.payload.size());
        CHECK(estimate.textureBytes == textures);
        CHECK(estimate.largestTextureBytes == largest);
        CHECK(estimate.geometryBytes > 0 && estimate.materialBytes > 0);
        // A 1-texel tail is each 64x32 chain's last level.
        CHECK(estimate.textureTailBytes > 0 && estimate.textureTailBytes < textures);
        // A staged publication's largest frame: its publishing tick or one
        // whole texture.
        CHECK(estimate.stagedAtomicBytes(false, true) ==
            std::max(estimate.materialBytes, largest));
        CHECK(estimate.stagedAtomicBytes(true, false) ==
            std::max(estimate.materialBytes, largest));
        CHECK(estimate.stagedAtomicBytes(true, true) ==
            std::max(estimate.materialBytes + estimate.textureTailBytes, largest));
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

    // M7.9.4b: a revision whose geometry sections carry the resident
    // model's recorded checksums keeps the resident arena, staged or
    // synchronous: nothing converts to the GPU, no second arena exists, and
    // the swap frees none. Materials and texture references are not part of
    // the identity; a geometry section is.
    bool testUnchangedGeometryKeepsTheResidentArena() {
        std::optional<CookedFixture> fixture = cookFixture(64);
        CHECK(fixture);
        const size_t views = fixture->product.textureViews.size();
        FakeRenderBackend backend;
        const auto arenas = [&] { return backend.count(BackendCall::Kind::AllocateGeometryArena); };
        const auto freedArenas = [&] { return backend.count(BackendCall::Kind::FreeGeometryArena); };
        const auto parts = [&] { return backend.count(BackendCall::Kind::UploadGeometryArenaBytes); };
        constexpr TextureStreamingBudget kUnlimited{ .bytes = ~0ull, .cpuMilliseconds = 1.0e9 };
        const auto withChecksum = [&](uint32_t sectionId, char cookKey) {
            auto artifact = std::make_shared<CookedArtifact>(fixture->artifact);
            artifact->cookKey = std::string(64, cookKey);
            for (CookSection& section : artifact->sections)
                if (section.id == sectionId) section.checksum = std::string(64, '0');
            return artifact;
        };
        const auto product = std::make_shared<const CookedModelProductData>(fixture->product);
        {
            AssetManager manager(&backend);
            const std::shared_ptr<ModelAsset> model =
                manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact);
            CHECK(model && !model->geometryIdentity.empty());
            const std::vector<GeometryHandle> resident = model->geometryArena;
            const std::string identity = model->geometryIdentity;
            CHECK(arenas() == 1);

            // Staged, every view changed: the textures stage, the geometry
            // converts but uploads nothing, and the swap keeps the arena.
            {
                const auto [artifact, edited] = revision(*fixture, 'k', views, 0x5au, true);
                const uint64_t geometryBytes = backend.geometryBytes;
                (void)manager.stageSelfContainedModelRevision(artifact, edited);
                const TextureStreamingTick upload = manager.streamTextures(kUnlimited);
                CHECK(upload.stagedTextures == views);
                CHECK(upload.reusedGeometries == 1);
                CHECK(upload.stagedGeometries == 0 && upload.stagedGeometryParts == 0);
                CHECK(upload.revisionsSwapped == 0);
                CHECK(arenas() == 1 && parts() == 0);
                CHECK(backend.geometryBytes == geometryBytes);
                const TextureStreamingTick swap = manager.streamTextures(kUnlimited);
                CHECK(swap.revisionsSwapped == 1);
                CHECK(model->artifactCookKey == artifact->cookKey);
                CHECK(model->geometryArena == resident);
                CHECK(model->geometryIdentity == identity);
                CHECK(freedArenas() == 0);
            }

            // Synchronous: the same.
            {
                const auto [artifact, edited] = revision(*fixture, 'l', 1, 0x21u, true);
                (void)manager.replaceSelfContainedModelFromCookedProduct(*artifact, *edited);
                CHECK(model->artifactCookKey == artifact->cookKey);
                CHECK(model->geometryArena == resident);
                CHECK(arenas() == 1 && freedArenas() == 0);
            }

            // A material section (or texture references) differing: still
            // the resident geometry.
            {
                const auto artifact = withChecksum(kCookedModelMaterialSection, 'm');
                (void)manager.replaceSelfContainedModelFromCookedProduct(*artifact, *product);
                CHECK(model->artifactCookKey == artifact->cookKey);
                CHECK(model->geometryArena == resident);
                CHECK(arenas() == 1 && freedArenas() == 0);
            }

            // A vertex section differing: a new arena, the old one freed.
            {
                const auto artifact = withChecksum(kCookedModelVertexSection, 'n');
                (void)manager.stageSelfContainedModelRevision(artifact, product);
                const TextureStreamingTick upload = manager.streamTextures(kUnlimited);
                CHECK(upload.reusedGeometries == 0 && upload.stagedGeometries == 1);
                CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 1);
                CHECK(model->geometryArena != resident);
                CHECK(model->geometryIdentity != identity && !model->geometryIdentity.empty());
                CHECK(arenas() == 2 && freedArenas() == 1);
            }

            // An unknown identity (no recorded checksums) never matches.
            {
                const auto [artifact, edited] = revision(*fixture, 'o', 0, 0u);
                (void)manager.replaceSelfContainedModelFromCookedProduct(*artifact, *edited);
                CHECK(model->geometryIdentity.empty());
                CHECK(arenas() == 3 && freedArenas() == 2);
                const auto [next, nextProduct] = revision(*fixture, 'q', 0, 0u);
                (void)manager.stageSelfContainedModelRevision(next, nextProduct);
                CHECK(manager.streamTextures(kUnlimited).stagedGeometries == 1);
                CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 1);
                CHECK(arenas() == 4 && freedArenas() == 3);
            }

            // Staged to keep the arena, but the resident changes before the
            // swap (a synchronous revision cancels the staged one).
            {
                const auto [artifact, edited] = revision(*fixture, 'r', 1, 0x31u, true);
                (void)manager.replaceSelfContainedModelFromCookedProduct(*artifact, *edited);
                CHECK(!model->geometryIdentity.empty());
                const std::vector<GeometryHandle> kept = model->geometryArena;
                const auto [staged, stagedProduct] = revision(*fixture, 's', 1, 0x41u, true);
                (void)manager.stageSelfContainedModelRevision(staged, stagedProduct);
                const auto [sync, syncProduct] = revision(*fixture, 't', 1, 0x51u, true);
                (void)manager.replaceSelfContainedModelFromCookedProduct(*sync, *syncProduct);
                CHECK(manager.pendingStagedRevisions() == 0);
                CHECK(model->geometryArena == kept);
                CHECK(arenas() == 5 && freedArenas() == 4);
            }
        }
        // Teardown frees the one arena left; none twice.
        CHECK(arenas() == freedArenas());
        return true;
    }

    // M7.9.4c: a staged revision's textures and arena parts upload with
    // deferred visibility, and it swaps only once the backend reports them
    // visible. A staged texture something else binds sooner is required from
    // the next frame. Loads are never deferred.
    bool testDeferredRevisionSwapsOnceVisible() {
        std::optional<CookedFixture> fixture = cookFixture(64);
        CHECK(fixture);
        const size_t views = fixture->product.textureViews.size();
        FakeRenderBackend backend;
        backend.holdDeferredUploads = true;
        constexpr TextureStreamingBudget kUnlimited{ .bytes = ~0ull, .cpuMilliseconds = 1.0e9 };
        AssetManager manager(&backend);
        const std::shared_ptr<ModelAsset> model =
            manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact);
        CHECK(model);
        CHECK(backend.lastDeferredTicket() == 0);

        // Every view and the geometry new: each staged upload is deferred.
        const auto [artifact, product] = revision(*fixture, 'v', views, 0x5au);
        (void)manager.stageSelfContainedModelRevision(artifact, product);
        const TextureStreamingTick upload = manager.streamTextures(kUnlimited);
        CHECK(upload.stagedTextures == views && upload.stagedGeometries == 1);
        const uint64_t ticket = backend.lastDeferredTicket();
        CHECK(ticket == views + upload.stagedGeometryParts);
        for (int tick = 0; tick < 3; ++tick) {
            const TextureStreamingTick waiting = manager.streamTextures(kUnlimited);
            CHECK(waiting.revisionsSwapped == 0 && waiting.pendingRevisions == 1);
            CHECK(model->artifactCookKey != artifact->cookKey);
        }
        backend.visibleDeferredTicket = ticket - 1;
        CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 0);
        backend.visibleDeferredTicket = ticket;
        CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 1);
        CHECK(model->artifactCookKey == artifact->cookKey);
        CHECK(backend.requiredDeferredTicket == 0);

        // A synchronous load of another model binding a staged texture before
        // it is visible requires that texture (only).
        const auto [next, nextProduct] = revision(*fixture, 'w', 1, 0x6bu);
        (void)manager.stageSelfContainedModelRevision(next, nextProduct);
        const TextureStreamingTick staged = manager.streamTextures(kUnlimited);
        CHECK(staged.stagedTextures == 1 && staged.stagedGeometryParts >= 1);
        const uint64_t pending = backend.lastDeferredTicket();
        CHECK(pending > ticket && !backend.deferredUploadsVisible(pending));
        // The texture went first, then the arena parts.
        const uint64_t textureTicket = pending - staged.stagedGeometryParts;
        CookedArtifact other = *next;
        constexpr std::array<uint8_t, 10> kOtherRandom{ 7, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
        other.assetGuid = AssetGuid::fromUuidV7Fields(0x0190000000ffull, kOtherRandom);
        other.cookKey = std::string(64, 'x');
        CHECK(manager.replaceSelfContainedModelFromCookedProduct(other, *nextProduct));
        CHECK(backend.requiredDeferredTicket == textureTicket);
        // Its arena is still deferred.
        CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 0);
        backend.visibleDeferredTicket = pending;
        CHECK(manager.streamTextures(kUnlimited).revisionsSwapped == 1);
        CHECK(model->artifactCookKey == next->cookKey);
        return true;
    }

    // M7.9.4d: a staged texture larger than a part uploads its coarse levels
    // first, then one finer level per part, all deferred; it becomes a shared
    // texture with its last part. A revision superseded part-way frees it.
    bool testStagedTexturesUploadInParts() {
        std::optional<CookedFixture> fixture = cookFixture(64);
        CHECK(fixture);
        const CookedModelTextureView& first = fixture->product.textureViews.front();
        const uint32_t levels = static_cast<uint32_t>(first.manifest.mips.size());
        CHECK(levels >= 3);
        FakeRenderBackend backend;
        const auto allocations = [&] { return backend.count(BackendCall::Kind::AllocateTexture); };
        const auto levelUploads = [&] {
            return backend.count(BackendCall::Kind::UploadTextureLevels);
        };
        const auto frees = [&] { return backend.count(BackendCall::Kind::FreeTexture); };
        // One upload a tick (the first always goes); every level a part.
        constexpr TextureStreamingBudget kPart{ .bytes = 1, .cpuMilliseconds = 1.0e9,
            .texturePartBytes = 1 };
        AssetManager manager(&backend);
        const std::shared_ptr<ModelAsset> model =
            manager.loadSelfContainedModelFromCookedArtifact(fixture->artifact);
        CHECK(model);

        const auto [artifact, product] = revision(*fixture, 'y', 1, 0x5au, true);
        (void)manager.stageSelfContainedModelRevision(artifact, product);
        const size_t allocationsBefore = allocations();
        const uint64_t bytesBefore = backend.textureBytes;
        const uint64_t ticketBefore = backend.lastDeferredTicket();
        // The last level alone, then each finer level, a tick each.
        for (uint32_t part = 0; part < levels; ++part) {
            const TextureStreamingTick tick = manager.streamTextures(kPart);
            CHECK(tick.stagedTextureParts == 1);
            CHECK(tick.stagedTextures == (part + 1 == levels ? 1u : 0u));
            CHECK(tick.revisionsSwapped == 0);
        }
        CHECK(allocations() == allocationsBefore + 1);
        CHECK(levelUploads() == levels - 1);
        CHECK(backend.textureBytes - bytesBefore ==
            product->textureViews.front().payload.size());
        CHECK(backend.lastDeferredTicket() == ticketBefore + levels);
        // Geometry kept (M7.9.4b): ready; the swap follows.
        uint32_t ticks = 0;
        while (model->artifactCookKey != artifact->cookKey) {
            CHECK(++ticks < 4);
            (void)manager.streamTextures(kPart);
        }

        // Superseded part-way: the partial texture is freed.
        const auto [older, olderProduct] = revision(*fixture, 'z', 1, 0x3cu, true);
        (void)manager.stageSelfContainedModelRevision(older, olderProduct);
        CHECK(manager.streamTextures(kPart).stagedTextureParts == 1);
        CHECK(manager.streamTextures(kPart).stagedTextureParts == 1);
        const size_t freesBefore = frees();
        const auto [newer, newerProduct] = revision(*fixture, 'Z', 0, 0u, true);
        (void)manager.stageSelfContainedModelRevision(newer, newerProduct);
        CHECK(frees() == freesBefore + 1);
        CHECK(manager.pendingStagedRevisions() == 1);

        // A texture no larger than a part uploads whole, as before.
        constexpr TextureStreamingBudget kWhole{ .bytes = ~0ull, .cpuMilliseconds = 1.0e9 };
        const auto [whole, wholeProduct] = revision(*fixture, 'W', 1, 0x77u, true);
        (void)manager.stageSelfContainedModelRevision(whole, wholeProduct);
        const size_t levelUploadsBefore = levelUploads();
        const TextureStreamingTick tick = manager.streamTextures(kWhole);
        CHECK(tick.stagedTextures == 1 && tick.stagedTextureParts == 0);
        CHECK(levelUploads() == levelUploadsBefore);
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
    run(testStagedFirstPublication(), "Staged first publication");
    run(testUnchangedGeometryKeepsTheResidentArena(),
        "Unchanged geometry keeps the resident arena");
    run(testDeferredRevisionSwapsOnceVisible(),
        "Deferred revision swaps once visible");
    run(testStagedTexturesUploadInParts(), "Staged textures upload in parts");
    run(testModelUploadEstimate(), "Model upload estimate");
    return passed ? 0 : 1;
}
