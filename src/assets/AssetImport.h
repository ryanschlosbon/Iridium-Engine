#pragma once

#include "assets/AssetMetadata.h"
#include "assets/cooker/ImporterRegistry.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace Iridium {

    struct AssetImportResult {
        std::filesystem::path sourcePath;
        std::filesystem::path metadataPath;
        AssetMetadata metadata;
        size_t preservedSubassets = 0;
        size_t createdSubassets = 0;
        size_t dependencyCount = 0;
        std::vector<CookDiagnostic> diagnostics;
        // Set when a sidecar already existed. removedSubassets counts its
        // subassets the source no longer contains.
        std::optional<uint32_t> previousImporterVersion;
        size_t removedSubassets = 0;
        // The copy of the previous sidecar kept when the importer version
        // changed (empty otherwise).
        std::filesystem::path backupPath;
    };

    // M8.0: moving a sidecar to the importer that automatic selection picks
    // today. Identity (asset and matched subasset GUIDs) and settings are
    // kept. The previous sidecar is copied to assetImporterBackupPath before
    // the atomic replace, and any failure leaves the sidecar untouched.
    enum class AssetImporterUpgradeStatus : uint8_t {
        AlreadyCurrent,
        Upgraded,
        WouldUpgrade,   // dry run
    };

    struct AssetImporterUpgradeResult {
        AssetImporterUpgradeStatus status =
            AssetImporterUpgradeStatus::AlreadyCurrent;
        uint32_t previousVersion = 0;
        uint32_t currentVersion = 0;
        // Settings keys of the previous sidecar that the current importer
        // does not carry forward.
        std::vector<std::string> droppedSettings;
        AssetImportResult import;
    };

    [[nodiscard]] AssetImporterUpgradeResult upgradeAssetImporter(
        const std::filesystem::path& sourcePath,
        const ImporterRegistry& importers,
        bool dryRun = false,
        std::stop_token stopToken = {});

    // "<sidecar>.bak-v<version>": not a sidecar name, so discovery ignores it.
    [[nodiscard]] std::filesystem::path assetImporterBackupPath(
        const std::filesystem::path& sidecarPath, uint32_t version);

    // Puts back the backup of the highest importer version beside the
    // source's sidecar (the one the last upgrade wrote) and returns its path.
    // Throws when there is none. The backup file is kept.
    std::filesystem::path restoreAssetImporterBackup(
        const std::filesystem::path& sourcePath);

    // The highest registered implementation version of importerId.
    [[nodiscard]] std::optional<uint32_t> latestImporterVersion(
        const ImporterRegistry& importers, std::string_view importerId);

    // Parses source and updates its sidecar without cooking or publishing runtime
    // resources. Existing GUIDs survive deterministic reimport and subasset matching.
    [[nodiscard]] AssetImportResult importAssetSource(
        const std::filesystem::path& sourcePath,
        const ImporterRegistry& importers,
        std::stop_token stopToken = {});
    [[nodiscard]] AssetImportResult updateAssetImportSettings(
        const std::filesystem::path& sourcePath,
        const ImporterRegistry& importers,
        nlohmann::json settings,
        std::stop_token stopToken = {});

    [[nodiscard]] ImporterRegistry createStandardAssetImporterRegistry();

} // namespace Iridium
