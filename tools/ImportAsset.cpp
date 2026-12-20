#include "assets/AssetImport.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

    using namespace Iridium;

    constexpr std::string_view kSidecarSuffix = ".iridium.meta";

    int usage() {
        std::cerr <<
            "Usage:\n"
            "  IridiumImportAsset <source>\n"
            "      Import a source, or refresh its sidecar.\n"
            "  IridiumImportAsset --upgrade <source> [--dry-run]\n"
            "      Move the source's sidecar to the current importer. Identity and\n"
            "      settings are kept; the previous sidecar stays as\n"
            "      <sidecar>.bak-v<version>.\n"
            "  IridiumImportAsset --upgrade-all <directory> [--dry-run]\n"
            "      Upgrade every sidecar under a directory.\n"
            "  IridiumImportAsset --restore <source>\n"
            "      Put back the sidecar an upgrade replaced.\n";
        return 1;
    }

    const char* statusName(AssetImporterUpgradeStatus status) {
        switch (status) {
        case AssetImporterUpgradeStatus::AlreadyCurrent: return "current";
        case AssetImporterUpgradeStatus::Upgraded: return "upgraded";
        case AssetImporterUpgradeStatus::WouldUpgrade: return "would-upgrade";
        }
        return "unknown";
    }

    nlohmann::ordered_json describe(const AssetImporterUpgradeResult& result) {
        const AssetImportResult& imported = result.import;
        return {
            { "status", statusName(result.status) },
            { "source", imported.sourcePath.generic_string() },
            { "sidecar", imported.metadataPath.generic_string() },
            { "assetGuid", imported.metadata.assetGuid.toString() },
            { "importer", imported.metadata.importerId },
            { "previousVersion", result.previousVersion },
            { "importerVersion", result.currentVersion },
            { "subassets", imported.metadata.subassets.size() },
            { "preserved", imported.preservedSubassets },
            { "created", imported.createdSubassets },
            { "removed", imported.removedSubassets },
            { "droppedSettings", result.droppedSettings },
            { "backup", imported.backupPath.generic_string() },
        };
    }

    int upgradeAll(const std::filesystem::path& root, bool dryRun,
        const ImporterRegistry& importers) {
        if (!std::filesystem::is_directory(root)) {
            std::cerr << "Not a directory: " << root.generic_string() << '\n';
            return 1;
        }
        std::vector<std::filesystem::path> sidecars;
        for (const auto& entry :
                std::filesystem::recursive_directory_iterator(root,
                    std::filesystem::directory_options::skip_permission_denied)) {
            if (entry.is_regular_file() &&
                entry.path().filename().string().ends_with(kSidecarSuffix)) {
                sidecars.push_back(entry.path());
            }
        }
        std::ranges::sort(sidecars);
        nlohmann::ordered_json report = nlohmann::ordered_json::array();
        size_t failed = 0;
        for (const std::filesystem::path& sidecar : sidecars) {
            std::string sourceName = sidecar.filename().string();
            sourceName.resize(sourceName.size() - kSidecarSuffix.size());
            const std::filesystem::path source =
                sidecar.parent_path() / sourceName;
            try {
                if (!std::filesystem::is_regular_file(source)) {
                    throw std::runtime_error(
                        "The sidecar's source file is missing.");
                }
                // Sidecars written by something other than a registered
                // importer (editor scene documents) are not ours to upgrade.
                const AssetMetadataReadResult metadata =
                    readAssetMetadata(sidecar);
                if (metadata.metadata && !latestImporterVersion(
                        importers, metadata.metadata->importerId)) {
                    report.push_back({
                        { "status", "skipped" },
                        { "sidecar", sidecar.generic_string() },
                        { "importer", metadata.metadata->importerId },
                    });
                    continue;
                }
                report.push_back(describe(
                    upgradeAssetImporter(source, importers, dryRun)));
            }
            catch (const std::exception& exception) {
                ++failed;
                report.push_back({
                    { "status", "failed" },
                    { "sidecar", sidecar.generic_string() },
                    { "error", exception.what() },
                });
            }
        }
        std::cout << report.dump(2) << '\n';
        return failed == 0 ? 0 : 3;
    }

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string_view> arguments(argv + 1, argv + argc);
    if (arguments.empty()) return usage();
    try {
        const ImporterRegistry importers =
            createStandardAssetImporterRegistry();
        const std::string_view command = arguments[0];
        if (command == "--upgrade" || command == "--upgrade-all") {
            const bool dryRun =
                arguments.size() == 3 && arguments[2] == "--dry-run";
            if (arguments.size() < 2 || arguments.size() > 3 ||
                (arguments.size() == 3 && !dryRun)) {
                return usage();
            }
            if (command == "--upgrade-all") {
                return upgradeAll(arguments[1], dryRun, importers);
            }
            std::cout << describe(upgradeAssetImporter(
                arguments[1], importers, dryRun)).dump(2) << '\n';
            return 0;
        }
        if (command == "--restore") {
            if (arguments.size() != 2) return usage();
            const std::filesystem::path backup =
                restoreAssetImporterBackup(arguments[1]);
            std::cout << nlohmann::ordered_json{
                { "status", "restored" },
                { "backup", backup.generic_string() },
            }.dump(2) << '\n';
            return 0;
        }
        if (arguments.size() != 1 || command.starts_with("--")) return usage();

        const AssetImportResult imported =
            importAssetSource(arguments[0], importers);
        std::cout << nlohmann::ordered_json{
            { "status", "imported" },
            { "source", imported.sourcePath.generic_string() },
            { "sidecar", imported.metadataPath.generic_string() },
            { "assetGuid", imported.metadata.assetGuid.toString() },
            { "importer", imported.metadata.importerId },
            { "importerVersion", imported.metadata.importerVersion },
            { "subassets", imported.metadata.subassets.size() },
            { "preserved", imported.preservedSubassets },
            { "created", imported.createdSubassets },
            { "dependencies", imported.dependencyCount },
            { "diagnostics", imported.diagnostics.size() },
        }.dump(2) << '\n';
        return 0;
    }
    catch (const std::exception& exception) {
        std::cerr << "Asset import failed: "
            << exception.what() << '\n';
        return 3;
    }
}
