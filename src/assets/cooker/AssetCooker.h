#pragma once

#include "assets/AssetMetadata.h"
#include "assets/cooker/CookKey.h"
#include "assets/cooker/ImporterRegistry.h"
#include "assets/cooker/LocalDerivedDataCache.h"

#include <filesystem>
#include <memory>
#include <stop_token>

namespace Iridium {

    // M7.9.1c: a cooker feature version ending in this suffix asks importers
    // for separately addressed child artifacts (AssetCookContext::
    // childArtifacts). Because the feature version is part of the CookKey and
    // of the warm-cache receipt identity, the two product forms never share a
    // key, and existing keys without the suffix are unchanged.
    inline constexpr std::string_view kChildArtifactsFeatureSuffix =
        "+child-artifacts-v1";

    [[nodiscard]] std::string withChildArtifacts(std::string cookerFeatureVersion);
    [[nodiscard]] bool requestsChildArtifacts(
        std::string_view cookerFeatureVersion) noexcept;

    struct PreparedAssetCook {
        AssetGuid assetGuid;
        AssetCookContext context;
        std::shared_ptr<const AssetImporter> importer;
        NormalizedImportSettings settings;
        ParsedSourceAsset source;
        std::vector<AssetDependency> resolvedDependencies;
        CookTarget target;
        std::string sourceContentHash;
        std::string settingsHash;
        std::string cookKey;
        std::string cookerFeatureVersion;
        std::vector<CookDiagnostic> diagnostics;

        [[nodiscard]] bool valid() const noexcept {
            return importer != nullptr && !hasCookErrors(diagnostics) &&
                settings.valid() && !hasCookErrors(source.diagnostics);
        }
    };

    [[nodiscard]] PreparedAssetCook prepareAssetCook(
        const ImporterRegistry& registry,
        const std::filesystem::path& assetRoot,
        const std::filesystem::path& sourceRelativePath,
        const AssetMetadata& metadata,
        const CookTarget& target,
        std::string cookerFeatureVersion,
        std::stop_token stopToken = {});

    // An uncached build. Throws when the product has child artifacts; use
    // buildPreparedArtifactSet for cooks that request them.
    [[nodiscard]] CookedArtifactBlob buildPreparedArtifact(
        const PreparedAssetCook& prepared,
        std::stop_token stopToken = {});

    struct PreparedArtifactSet {
        CookedArtifactBlob parent;
        // In the order the parent references them; keyed by CookKey.
        std::vector<std::pair<std::string, CookedArtifactBlob>> children;
    };
    // An uncached build that returns the parent and its children.
    [[nodiscard]] PreparedArtifactSet buildPreparedArtifactSet(
        const PreparedAssetCook& prepared,
        std::stop_token stopToken = {});

    [[nodiscard]] std::shared_future<DdcRequestResult> requestPreparedCook(
        DerivedDataCache& cache,
        const PreparedAssetCook& prepared,
        std::stop_token stopToken = {});
    [[nodiscard]] std::shared_future<DdcRequestResult> requestPreparedCook(
        DerivedDataCache& cache,
        std::shared_ptr<const PreparedAssetCook> prepared,
        std::stop_token stopToken = {});
    // M7R R5b.2: as above, and calls onComplete with the result (inline for an
    // invalid preparation). Task-system work continues through onComplete
    // instead of blocking on the future.
    [[nodiscard]] std::shared_future<DdcRequestResult> requestPreparedCook(
        DerivedDataCache& cache,
        std::shared_ptr<const PreparedAssetCook> prepared,
        std::stop_token stopToken,
        DdcCompletion onComplete);
    // M7R R5b.2: the cook on the calling thread (DerivedDataCache::resolve):
    // a cache read, else build and store. For a serial requester that would
    // otherwise block a task on requestPreparedCook(...).get().
    [[nodiscard]] DdcRequestResult resolvePreparedCook(
        DerivedDataCache& cache,
        std::shared_ptr<const PreparedAssetCook> prepared,
        std::stop_token stopToken = {});
    // M7.9.1c integrity recovery: builds on the calling thread and stores the
    // children, then the parent, bypassing the cache read. For a cache hit
    // whose children turned out to be missing or corrupt. The rebuilt parent
    // is byte-identical to the cached one, so its store is a no-op and only
    // the children are restored. Returns Built, Cancelled or Failed. Needs a
    // source-parsed preparation: one made from a warm-cache receipt cannot
    // build.
    [[nodiscard]] DdcRequestResult rebuildPreparedCook(
        DerivedDataCache& cache,
        const PreparedAssetCook& prepared,
        std::stop_token stopToken = {});

} // namespace Iridium
