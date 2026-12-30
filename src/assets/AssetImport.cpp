#include "assets/AssetImport.h"

#include "assets/color/CubeLutImporter.h"
#include "assets/cooker/TextFixtureImporter.h"
#include "assets/model/GltfModelImporter.h"
#include "assets/texture/TextureImporter.h"
#include "assets/environment/EnvironmentImporter.h"
#include "assets/environment/BakedProbeEnvironmentImporter.h"

#include <algorithm>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>

namespace Iridium {

    namespace {

        std::vector<std::byte> readFile(
            const std::filesystem::path& path,
            std::stop_token stopToken) {
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (!input) {
                throw std::runtime_error(
                    "Could not open source: " + path.generic_string());
            }
            const std::streamsize size = input.tellg();
            if (size < 0) {
                throw std::runtime_error(
                    "Could not size source: " + path.generic_string());
            }
            input.seekg(0, std::ios::beg);
            std::vector<std::byte> result(static_cast<size_t>(size));
            constexpr size_t chunkSize =
                4ull * 1024ull * 1024ull;
            size_t offset = 0;
            while (offset < result.size()) {
                if (stopToken.stop_requested()) {
                    throw std::runtime_error(
                        "Asset import cancelled.");
                }
                const size_t count = std::min(
                    chunkSize,
                    result.size() - offset);
                if (!input.read(
                        reinterpret_cast<char*>(
                            result.data() + offset),
                        static_cast<std::streamsize>(
                            count))) {
                    throw std::runtime_error(
                        "Could not read source: " +
                        path.generic_string());
                }
                offset += count;
            }
            return result;
        }

        std::string firstDiagnostic(
            const std::vector<CookDiagnostic>& diagnostics,
            std::string fallback) {
            for (const CookDiagnostic& diagnostic : diagnostics) {
                if (diagnostic.severity == CookDiagnosticSeverity::Error) {
                    return diagnostic.code + ": " + diagnostic.message;
                }
            }
            return fallback;
        }

    } // namespace

    ImporterRegistry createStandardAssetImporterRegistry() {
        ImporterRegistry registry;
        registry.registerImporter(std::make_shared<TextFixtureImporter>());
        registry.registerImporter(std::make_shared<TextureImporter>());
        registry.registerImporter(std::make_shared<EnvironmentImporter>());
        registry.registerImporter(
            std::make_shared<BakedProbeEnvironmentImporter>());
        registerGltfModelImporters(registry);
        registry.registerImporter(std::make_shared<CubeLutImporter>());   // M9c C5c
        return registry;
    }

    namespace {

    AssetImportResult importAssetSourceImpl(
        const std::filesystem::path& requestedSourcePath,
        const ImporterRegistry& importers,
        const nlohmann::json* settingsOverride,
        std::stop_token stopToken,
        bool writeSidecar = true) {
        const std::filesystem::path source =
            std::filesystem::absolute(requestedSourcePath).lexically_normal();
        if (!std::filesystem::is_regular_file(source)) {
            throw std::runtime_error(
                "Asset import source is not a regular file.");
        }
        const std::filesystem::path sidecar =
            assetMetadataSidecarPath(source);
        const std::vector<std::byte> bytes =
            readFile(source, stopToken);
        if (stopToken.stop_requested()) {
            throw std::runtime_error(
                "Asset import cancelled.");
        }
        const ImporterSelection selection =
            importers.selectAutomatic(source.filename(), bytes);
        if (!selection.valid()) {
            throw std::runtime_error(firstDiagnostic(
                selection.diagnostics,
                "No registered importer accepted the source."));
        }

        const ImporterDescriptor& descriptor =
            selection.importer->descriptor();
        std::optional<AssetMetadata> existingMetadata;
        if (std::filesystem::is_regular_file(sidecar)) {
            const AssetMetadataReadResult existing =
                readAssetMetadata(sidecar);
            if (!existing.metadata || existing.hasErrors()) {
                throw std::runtime_error(
                    "Existing metadata sidecar is invalid.");
            }
            if (existing.metadata->importerId != descriptor.id ||
                existing.metadata->importerVersion >
                    descriptor.implementationVersion) {
                throw std::runtime_error(
                    "Existing metadata selects a different or newer importer.");
            }
            existingMetadata = *existing.metadata;
        }

        const NormalizedImportSettings settings =
            selection.importer->normalizeSettings(
                existingMetadata
                    ? existingMetadata->settingsSchemaVersion
                    : descriptor.currentSettingsSchemaVersion,
                settingsOverride
                    ? *settingsOverride
                    : existingMetadata
                        ? existingMetadata->settings
                        : nlohmann::json::object(),
                true);
        if (!settings.valid()) {
            throw std::runtime_error(firstDiagnostic(
                settings.diagnostics,
                "Importer settings failed normalization."));
        }
        const ParsedSourceAsset parsed = selection.importer->parse({
            .relativePath = source.filename(),
            .resolvedPath = source,
            .bytes = bytes,
            .stopToken = stopToken,
            .metadataOnly = true,
        }, settings);
        if (hasCookErrors(parsed.diagnostics)) {
            throw std::runtime_error(firstDiagnostic(
                parsed.diagnostics, "Asset source parsing failed."));
        }

        AssetImportResult result{
            .sourcePath = source,
            .metadataPath = sidecar,
            .diagnostics = parsed.diagnostics,
        };
        if (existingMetadata) {
            result.metadata = *existingMetadata;
            result.previousImporterVersion =
                existingMetadata->importerVersion;
        }
        else {
            result.metadata.assetGuid = createAssetGuidV7();
            result.metadata.assetType = descriptor.assetTypes.front();
            result.metadata.importerId = descriptor.id;
        }
        result.metadata.importerVersion =
            descriptor.implementationVersion;
        result.metadata.settingsSchemaVersion = settings.schemaVersion;
        result.metadata.settings = settings.values;

        const std::vector<SubassetMatch> matches =
            matchSubassets(result.metadata.subassets,
                parsed.discoveredSubassets);
        std::vector<SubassetMetadata> updated;
        updated.reserve(matches.size());
        for (const SubassetMatch& match : matches) {
            if (stopToken.stop_requested()) {
                throw std::runtime_error(
                    "Asset import cancelled.");
            }
            if (match.method == SubassetMatchMethod::Ambiguous) {
                throw std::runtime_error(
                    "Ambiguous subasset fingerprint match for " +
                    match.discovered.sourceKey +
                    "; metadata was not changed.");
            }
            const AssetGuid guid = match.existingGuid
                ? *match.existingGuid : createAssetGuidV7();
            if (match.existingGuid) ++result.preservedSubassets;
            else ++result.createdSubassets;
            updated.push_back({
                .guid = guid,
                .assetType = match.discovered.assetType,
                .sourceKey = match.discovered.sourceKey,
                .structuralFingerprint =
                    match.discovered.structuralFingerprint,
            });
        }
        for (const SubassetMetadata& previous :
                result.metadata.subassets) {
            if (std::ranges::none_of(updated,
                    [&previous](const SubassetMetadata& kept) {
                        return kept.guid == previous.guid;
                    })) {
                ++result.removedSubassets;
            }
        }
        result.metadata.subassets = std::move(updated);
        result.dependencyCount = parsed.dependencies.size();

        if (stopToken.stop_requested()) {
            throw std::runtime_error(
                "Asset import cancelled.");
        }
        if (!writeSidecar) return result;
        // M8.0: an importer version change keeps the previous sidecar beside
        // the new one, so the change can be put back by hand or by
        // restoreAssetImporterBackup.
        if (existingMetadata &&
            existingMetadata->importerVersion !=
                descriptor.implementationVersion) {
            const std::filesystem::path backup =
                assetImporterBackupPath(
                    sidecar, existingMetadata->importerVersion);
            std::error_code copyError;
            std::filesystem::copy_file(sidecar, backup,
                std::filesystem::copy_options::overwrite_existing,
                copyError);
            if (copyError) {
                throw std::runtime_error(
                    "Could not back up the metadata sidecar: " +
                    copyError.message() +
                    "; metadata was not changed.");
            }
            result.backupPath = backup;
        }
        std::string writeError;
        if (!writeAssetMetadataAtomic(
            sidecar, result.metadata, writeError)) {
            if (!result.backupPath.empty()) {
                std::error_code ignored;
                std::filesystem::remove(result.backupPath, ignored);
            }
            throw std::runtime_error(writeError);
        }
        return result;
    }

    } // namespace

    AssetImportResult importAssetSource(
        const std::filesystem::path& sourcePath,
        const ImporterRegistry& importers,
        std::stop_token stopToken) {
        return importAssetSourceImpl(
            sourcePath, importers, nullptr,
            stopToken);
    }

    AssetImportResult updateAssetImportSettings(
        const std::filesystem::path& sourcePath,
        const ImporterRegistry& importers,
        nlohmann::json settings,
        std::stop_token stopToken) {
        return importAssetSourceImpl(
            sourcePath, importers, &settings,
            stopToken);
    }

    std::filesystem::path assetImporterBackupPath(
        const std::filesystem::path& sidecarPath, uint32_t version) {
        std::filesystem::path backup = sidecarPath;
        backup += ".bak-v" + std::to_string(version);
        return backup;
    }

    std::optional<uint32_t> latestImporterVersion(
        const ImporterRegistry& importers, std::string_view importerId) {
        std::optional<uint32_t> latest;
        for (const ImporterDescriptor& descriptor :
                importers.descriptors()) {
            if (descriptor.id != importerId) continue;
            latest = std::max(latest.value_or(0u),
                descriptor.implementationVersion);
        }
        return latest;
    }

    AssetImporterUpgradeResult upgradeAssetImporter(
        const std::filesystem::path& sourcePath,
        const ImporterRegistry& importers,
        bool dryRun,
        std::stop_token stopToken) {
        const std::filesystem::path source =
            std::filesystem::absolute(sourcePath).lexically_normal();
        const std::filesystem::path sidecar =
            assetMetadataSidecarPath(source);
        if (!std::filesystem::is_regular_file(sidecar)) {
            throw std::runtime_error(
                "Importer upgrade needs an existing metadata sidecar.");
        }
        const AssetMetadataReadResult existing =
            readAssetMetadata(sidecar);
        if (!existing.metadata || existing.hasErrors()) {
            throw std::runtime_error(
                "Existing metadata sidecar is invalid.");
        }

        AssetImporterUpgradeResult result;
        result.previousVersion = existing.metadata->importerVersion;
        // The first pass never writes: it proves that the current importer
        // accepts the source and the settings and that every subasset
        // matches, and it tells an up-to-date sidecar from an old one.
        result.import = importAssetSourceImpl(
            source, importers, nullptr, stopToken, false);
        result.currentVersion = result.import.metadata.importerVersion;
        if (existing.metadata->settings.is_object()) {
            for (const auto& [key, value] :
                    existing.metadata->settings.items()) {
                if (!result.import.metadata.settings.contains(key)) {
                    result.droppedSettings.push_back(key);
                }
            }
        }
        if (result.currentVersion == result.previousVersion) {
            result.status = AssetImporterUpgradeStatus::AlreadyCurrent;
            return result;
        }
        if (dryRun) {
            result.status = AssetImporterUpgradeStatus::WouldUpgrade;
            return result;
        }
        result.import = importAssetSourceImpl(
            source, importers, nullptr, stopToken, true);
        result.status = AssetImporterUpgradeStatus::Upgraded;
        return result;
    }

    std::filesystem::path restoreAssetImporterBackup(
        const std::filesystem::path& sourcePath) {
        const std::filesystem::path sidecar = assetMetadataSidecarPath(
            std::filesystem::absolute(sourcePath).lexically_normal());
        const std::string prefix =
            sidecar.filename().string() + ".bak-v";
        std::optional<uint32_t> newest;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(
                sidecar.parent_path(), error)) {
            const std::string name = entry.path().filename().string();
            if (!entry.is_regular_file() || !name.starts_with(prefix) ||
                name.size() == prefix.size()) {
                continue;
            }
            const std::string digits = name.substr(prefix.size());
            if (digits.size() > 9 || !std::ranges::all_of(digits,
                    [](char c) { return c >= '0' && c <= '9'; })) {
                continue;
            }
            newest = std::max(newest.value_or(0u),
                static_cast<uint32_t>(std::stoul(digits)));
        }
        if (!newest) {
            throw std::runtime_error(
                "No importer backup exists beside " +
                sidecar.generic_string() + ".");
        }
        const std::filesystem::path backup =
            assetImporterBackupPath(sidecar, *newest);
        const AssetMetadataReadResult parsed = readAssetMetadata(backup);
        if (!parsed.metadata || parsed.hasErrors()) {
            throw std::runtime_error(
                "The importer backup is not a valid metadata sidecar.");
        }
        // Copy, then replace, so the sidecar is never half-written and its
        // bytes equal the backup's.
        std::filesystem::path temporary = sidecar;
        temporary += ".restore.tmp";
        std::filesystem::copy_file(backup, temporary,
            std::filesystem::copy_options::overwrite_existing);
        std::filesystem::rename(temporary, sidecar, error);
        if (error) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            throw std::runtime_error(
                "Could not restore the metadata sidecar: " +
                error.message());
        }
        return backup;
    }

} // namespace Iridium
