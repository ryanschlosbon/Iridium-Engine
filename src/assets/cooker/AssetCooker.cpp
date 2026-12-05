#include "assets/cooker/AssetCooker.h"

#include "utils/Sha256.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace Iridium {

    namespace {

        std::vector<std::byte> readFile(
            const std::filesystem::path& path,
            std::stop_token stopToken) {
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (!input) throw std::runtime_error(
                "Could not open cook source: " + path.generic_string());
            const std::streamsize size = input.tellg();
            if (size < 0) throw std::runtime_error(
                "Could not size cook source: " + path.generic_string());
            input.seekg(0, std::ios::beg);
            std::vector<std::byte> bytes(static_cast<size_t>(size));
            constexpr size_t chunkSize =
                4ull * 1024ull * 1024ull;
            size_t offset = 0;
            while (offset < bytes.size()) {
                if (stopToken.stop_requested()) {
                    throw std::runtime_error(
                        "Asset cook preparation cancelled.");
                }
                const size_t count =
                    std::min(
                        chunkSize,
                        bytes.size() - offset);
                if (!input.read(
                        reinterpret_cast<char*>(
                            bytes.data() + offset),
                        static_cast<std::streamsize>(
                            count))) {
                    throw std::runtime_error(
                        "Could not read cook source: " +
                        path.generic_string());
                }
                offset += count;
            }
            return bytes;
        }

        void appendDiagnostics(std::vector<CookDiagnostic>& destination,
            const std::vector<CookDiagnostic>& source) {
            destination.insert(destination.end(), source.begin(), source.end());
        }

    } // namespace

    std::string withChildArtifacts(std::string cookerFeatureVersion) {
        if (!requestsChildArtifacts(cookerFeatureVersion)) {
            cookerFeatureVersion += kChildArtifactsFeatureSuffix;
        }
        return cookerFeatureVersion;
    }

    bool requestsChildArtifacts(std::string_view cookerFeatureVersion) noexcept {
        return cookerFeatureVersion.ends_with(kChildArtifactsFeatureSuffix);
    }

    PreparedAssetCook prepareAssetCook(
        const ImporterRegistry& registry,
        const std::filesystem::path& assetRoot,
        const std::filesystem::path& sourceRelativePath,
        const AssetMetadata& metadata,
        const CookTarget& target,
        std::string cookerFeatureVersion,
        std::stop_token stopToken) {
        PreparedAssetCook result{
            .assetGuid = metadata.assetGuid,
            .context = {
                .assetGuid = metadata.assetGuid,
                .subassets = metadata.subassets,
                .childArtifacts = requestsChildArtifacts(cookerFeatureVersion),
            },
            .target = target,
            .cookerFeatureVersion = std::move(cookerFeatureVersion),
        };
        try {
            if (stopToken.stop_requested()) {
                throw std::runtime_error(
                    "Asset cook preparation cancelled.");
            }
            const ImporterSelection selection = registry.selectExplicit(
                metadata.importerId, metadata.importerVersion);
            appendDiagnostics(result.diagnostics, selection.diagnostics);
            if (!selection.valid()) return result;
            result.importer = selection.importer;
            result.settings = result.importer->normalizeSettings(
                metadata.settingsSchemaVersion, metadata.settings, true);
            appendDiagnostics(result.diagnostics, result.settings.diagnostics);
            if (!result.settings.valid()) return result;
            result.settingsHash = sha256(result.settings.canonicalBytes);

            const std::filesystem::path sourcePath =
                assetRoot / sourceRelativePath;
            const std::vector<std::byte> sourceBytes =
                readFile(
                    sourcePath,
                    stopToken);
            result.sourceContentHash = sha256(sourceBytes);
            if (stopToken.stop_requested()) {
                throw std::runtime_error(
                    "Asset cook preparation cancelled.");
            }
            result.source = result.importer->parse(
                {
                    .relativePath = sourceRelativePath,
                    .resolvedPath = sourcePath,
                    .bytes = sourceBytes,
                    .stopToken = stopToken,
                },
                result.settings);
            appendDiagnostics(result.diagnostics, result.source.diagnostics);
            if (hasCookErrors(result.source.diagnostics)) return result;

            result.resolvedDependencies = result.source.dependencies;
            for (AssetDependency& dependency : result.resolvedDependencies) {
                if (stopToken.stop_requested()) {
                    throw std::runtime_error(
                        "Asset cook preparation cancelled.");
                }
                if (dependency.type == AssetDependencyType::Tool &&
                    !dependency.contentHash.empty()) {
                    // A pinned embedded/library tool identity is already resolved.
                    // The importer implementation version and this exact content
                    // identity both participate in the cook key. An importer that
                    // declares its pinned tools must emit only those, because
                    // cook receipts are keyed by the declaration.
                    const std::vector<PinnedToolIdentity>& declared =
                        result.importer->descriptor().pinnedTools;
                    if (!declared.empty() &&
                        std::ranges::find(declared, PinnedToolIdentity{
                            dependency.location, dependency.contentHash }) ==
                            declared.end()) {
                        result.diagnostics.push_back({
                            .code = "COOK_TOOL_IDENTITY_UNDECLARED",
                            .field = dependency.location,
                            .message = "Importer emitted a pinned tool identity "
                                "its descriptor does not declare.",
                        });
                    }
                    continue;
                }
                if (dependency.type == AssetDependencyType::SourceFile ||
                    dependency.type == AssetDependencyType::Tool) {
                    const std::filesystem::path dependencyPath =
                        assetRoot / dependency.location;
                    std::error_code pathError;
                    const auto relative = std::filesystem::relative(
                        dependencyPath, assetRoot, pathError);
                    if (pathError || relative.empty() ||
                        relative.generic_string().starts_with("..") ||
                        !std::filesystem::is_regular_file(dependencyPath)) {
                        result.diagnostics.push_back({
                            .code = "COOK_DEPENDENCY_MISSING",
                            .field = dependency.location,
                            .message = "Required source/tool dependency is unavailable.",
                        });
                        continue;
                    }
                    dependency.location = relative.generic_string();
                    dependency.contentHash = sha256File(dependencyPath);
                    if (stopToken.stop_requested()) {
                        throw std::runtime_error(
                            "Asset cook preparation cancelled.");
                    }
                } else if (dependency.type == AssetDependencyType::Asset &&
                    dependency.contentHash.empty() &&
                    dependency.artifactHash.empty()) {
                    result.diagnostics.push_back({
                        .code = "COOK_ASSET_DEPENDENCY_UNRESOLVED",
                        .field = dependency.assetGuid
                            ? dependency.assetGuid->toString() : "",
                        .message = "Required asset dependency has no resolved hash.",
                    });
                }
            }
            if (hasCookErrors(result.diagnostics)) return result;
            std::sort(result.resolvedDependencies.begin(),
                result.resolvedDependencies.end());
            result.cookKey = calculateCookKey({
                .assetGuid = metadata.assetGuid,
                .importerId = result.importer->descriptor().id,
                .importerImplementationVersion =
                    result.importer->descriptor().implementationVersion,
                .settingsSchemaVersion = result.settings.schemaVersion,
                .canonicalSettings = result.settings.canonicalBytes,
                .sourceContentHash = result.sourceContentHash,
                .dependencies = result.resolvedDependencies,
                .target = target,
                .cookerFeatureVersion = result.cookerFeatureVersion,
            });
        } catch (const std::exception& exception) {
            result.diagnostics.push_back({
                .code = "COOK_PREPARE_EXCEPTION",
                .message = exception.what(),
            });
        }
        return result;
    }

    namespace {

        std::string firstErrorMessage(std::string message,
            const std::vector<CookDiagnostic>& diagnostics) {
            for (const CookDiagnostic& diagnostic : diagnostics) {
                if (diagnostic.severity == CookDiagnosticSeverity::Error) {
                    message += ": " + diagnostic.code + " " + diagnostic.message;
                }
            }
            return message;
        }

        // M7.9.1c: children are stored before the parent (whose store follows
        // this builder), so a stored parent always had its children stored.
        void storeChildArtifacts(DerivedDataCache& cache,
            const std::vector<CookChildArtifact>& children,
            const AssetCookContext& context, std::stop_token stopToken) {
            uint64_t stored = 0;
            const auto total = static_cast<uint64_t>(children.size());
            for (const CookChildArtifact& child : children) {
                if (stopToken.stop_requested()) {
                    throw std::runtime_error("Child artifact store was cancelled.");
                }
                if (!child.alreadyStored) {
                    const std::vector<CookDiagnostic> diagnostics =
                        cache.storeAtomic(child.cookKey, CookedArtifactBlob{
                            .bytes = child.bytes,
                            .artifactHash = child.artifactHash,
                        });
                    if (hasCookErrors(diagnostics)) {
                        throw std::runtime_error(firstErrorMessage(
                            "Child artifact " + child.cookKey + " could not be stored",
                            diagnostics));
                    }
                    ++stored;
                }
            }
            if (context.progress && total != 0) {
                context.progress({
                    .stage = "artifact",
                    .completed = 0,
                    .total = 1,
                    .detail = "Stored " + std::to_string(stored) + " of " +
                        std::to_string(total) + " child artifacts (" +
                        std::to_string(total - stored) + " already cached)",
                });
            }
        }

        PreparedArtifactSet buildPreparedArtifactWithCache(
            const PreparedAssetCook& prepared,
            DerivedDataCache* derivedDataCache,
            std::stop_token stopToken) {
            if (!prepared.valid()) {
                throw std::invalid_argument("Cannot build an invalid prepared cook.");
            }
            AssetCookContext context = prepared.context;
            context.derivedDataCache = derivedDataCache;
            if (context.progress) {
                context.progress({
                    .stage = "importer",
                    .detail = "Building deterministic importer product",
                });
            }
            CookProduct product = prepared.importer->cook(
                prepared.source, prepared.settings, prepared.target,
                context, stopToken);
            if (hasCookErrors(product.diagnostics)) {
                throw std::runtime_error(firstErrorMessage(
                    "Importer cook failed", product.diagnostics));
            }
            if (!product.children.empty() && !context.childArtifacts) {
                throw std::logic_error(
                    "Importer emitted child artifacts that the cook did not request.");
            }
            PreparedArtifactSet result;
            if (derivedDataCache) {
                storeChildArtifacts(*derivedDataCache, product.children,
                    context, stopToken);
            }
            else {
                result.children.reserve(product.children.size());
                for (CookChildArtifact& child : product.children) {
                    result.children.emplace_back(std::move(child.cookKey),
                        CookedArtifactBlob{
                            .bytes = std::move(child.bytes),
                            .artifactHash = std::move(child.artifactHash),
                        });
                }
            }
            if (context.progress) {
                context.progress({
                    .stage = "artifact",
                    .total = 1,
                    .detail = "Serializing parent cooked artifact",
                });
            }
            result.parent = serializeCookedArtifact({
                .assetGuid = prepared.assetGuid,
                .artifactType = std::move(product.artifactType),
                .artifactSchemaVersion = product.artifactSchemaVersion,
                .target = prepared.target,
                .cookKey = prepared.cookKey,
                .dependencies = prepared.resolvedDependencies,
                .sections = std::move(product.sections),
            });
            if (context.progress) {
                context.progress({
                    .stage = "artifact",
                    .completed = 1,
                    .total = 1,
                    .detail = "Parent cooked artifact serialized",
                });
            }
            return result;
        }

    } // namespace

    CookedArtifactBlob buildPreparedArtifact(
        const PreparedAssetCook& prepared,
        std::stop_token stopToken) {
        PreparedArtifactSet set = buildPreparedArtifactWithCache(
            prepared, nullptr, stopToken);
        if (!set.children.empty()) {
            throw std::logic_error(
                "The cook produced child artifacts; use buildPreparedArtifactSet.");
        }
        return std::move(set.parent);
    }

    PreparedArtifactSet buildPreparedArtifactSet(
        const PreparedAssetCook& prepared,
        std::stop_token stopToken) {
        return buildPreparedArtifactWithCache(prepared, nullptr, stopToken);
    }

    std::shared_future<DdcRequestResult> requestPreparedCook(
        DerivedDataCache& cache,
        const PreparedAssetCook& prepared,
        std::stop_token stopToken) {
        return requestPreparedCook(
            cache,
            std::make_shared<PreparedAssetCook>(prepared),
            stopToken);
    }

    std::shared_future<DdcRequestResult> requestPreparedCook(
        DerivedDataCache& cache,
        std::shared_ptr<const PreparedAssetCook> prepared,
        std::stop_token stopToken) {
        return requestPreparedCook(cache, std::move(prepared),
            stopToken, DdcCompletion{});
    }

    namespace {

        DdcRequestResult invalidPreparedCookResult(
            const PreparedAssetCook* prepared) {
            return {
                .status = DdcRequestStatus::Failed,
                .diagnostics = prepared
                    ? prepared->diagnostics
                    : std::vector<CookDiagnostic>{},
            };
        }

        DdcBuilder preparedCookBuilder(
            std::shared_ptr<const PreparedAssetCook> prepared,
            DerivedDataCache& cache) {
            return [prepared = std::move(prepared), &cache](
                std::stop_token token) {
                if (token.stop_requested()) return CookedArtifactBlob{};
                return buildPreparedArtifactWithCache(
                    *prepared, &cache, token).parent;
            };
        }

    } // namespace

    std::shared_future<DdcRequestResult> requestPreparedCook(
        DerivedDataCache& cache,
        std::shared_ptr<const PreparedAssetCook> prepared,
        std::stop_token stopToken,
        DdcCompletion onComplete) {
        if (!prepared || !prepared->valid()) {
            std::promise<DdcRequestResult> promise;
            promise.set_value(invalidPreparedCookResult(prepared.get()));
            std::shared_future<DdcRequestResult> future =
                promise.get_future().share();
            if (onComplete) {
                onComplete(future.get());
            }
            return future;
        }
        const std::string cookKey = prepared->cookKey;
        return cache.request(cookKey, stopToken,
            preparedCookBuilder(std::move(prepared), cache),
            std::move(onComplete));
    }

    DdcRequestResult resolvePreparedCook(
        DerivedDataCache& cache,
        std::shared_ptr<const PreparedAssetCook> prepared,
        std::stop_token stopToken) {
        if (!prepared || !prepared->valid()) {
            return invalidPreparedCookResult(prepared.get());
        }
        const std::string cookKey = prepared->cookKey;
        return cache.resolve(cookKey, stopToken,
            preparedCookBuilder(std::move(prepared), cache));
    }

    DdcRequestResult rebuildPreparedCook(
        DerivedDataCache& cache,
        const PreparedAssetCook& prepared,
        std::stop_token stopToken) {
        if (!prepared.valid()) return invalidPreparedCookResult(&prepared);
        try {
            CookedArtifactBlob parent = buildPreparedArtifactWithCache(
                prepared, &cache, stopToken).parent;
            if (stopToken.stop_requested()) {
                return { .status = DdcRequestStatus::Cancelled };
            }
            std::vector<CookDiagnostic> diagnostics =
                cache.storeAtomic(prepared.cookKey, parent);
            if (hasCookErrors(diagnostics)) {
                return {
                    .status = DdcRequestStatus::Failed,
                    .diagnostics = std::move(diagnostics),
                };
            }
            return {
                .status = DdcRequestStatus::Built,
                .blob = std::move(parent),
                .diagnostics = std::move(diagnostics),
            };
        }
        catch (const std::exception& exception) {
            if (stopToken.stop_requested()) {
                return { .status = DdcRequestStatus::Cancelled };
            }
            return {
                .status = DdcRequestStatus::Failed,
                .diagnostics = { CookDiagnostic{
                    .code = "COOK_REBUILD_EXCEPTION",
                    .message = exception.what(),
                } },
            };
        }
    }

} // namespace Iridium
