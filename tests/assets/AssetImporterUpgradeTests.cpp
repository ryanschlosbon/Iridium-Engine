// M8.0: moving a sidecar to the current importer keeps identity and settings,
// leaves a backup, changes nothing on failure or in a dry run, and can be put
// back.
#include "assets/AssetImport.h"
#include "assets/model/GltfModelImporter.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {

    using namespace Iridium;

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
            ("iridium-importer-upgrade-" +
                std::to_string(std::chrono::steady_clock::now()
                    .time_since_epoch().count()));
        TemporaryDirectory() {
            std::filesystem::create_directories(path);
        }
        ~TemporaryDirectory() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    };

    std::string readText(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(input), {} };
    }

    // A fixture model with a current sidecar, rewritten to the frozen
    // version 7 the way an old asset has it.
    struct LegacyAsset {
        TemporaryDirectory temporary;
        std::filesystem::path source = temporary.path / "model.gltf";
        std::filesystem::path sidecar = assetMetadataSidecarPath(source);
        ImporterRegistry importers = createStandardAssetImporterRegistry();
        AssetMetadata legacy;

        bool create() {
            std::filesystem::copy_file(
                std::filesystem::path(PROJECT_ROOT_DIR) / "tests" / "assets" /
                    "gltf_model_cooker_fixture.gltf",
                source);
            legacy = importAssetSource(source, importers).metadata;
            if (legacy.importerVersion != kGltfModelImporterVersion ||
                legacy.subassets.empty()) {
                return false;
            }
            legacy.importerVersion = kPreviousGltfModelImporterVersion;
            legacy.settings["import_scale"] = 2.5;
            std::string error;
            return writeAssetMetadataAtomic(sidecar, legacy, error);
        }
    };

    bool testUpgradeKeepsIdentityAndSettings() {
        LegacyAsset asset;
        CHECK(asset.create());
        const std::string before = readText(asset.sidecar);

        const AssetImporterUpgradeResult result =
            upgradeAssetImporter(asset.source, asset.importers);
        CHECK(result.status == AssetImporterUpgradeStatus::Upgraded);
        CHECK(result.previousVersion == kPreviousGltfModelImporterVersion);
        CHECK(result.currentVersion == kGltfModelImporterVersion);
        CHECK(result.droppedSettings.empty());
        CHECK(result.import.createdSubassets == 0);
        CHECK(result.import.removedSubassets == 0);
        CHECK(result.import.preservedSubassets ==
            asset.legacy.subassets.size());

        const AssetMetadataReadResult written =
            readAssetMetadata(asset.sidecar);
        CHECK(written.metadata && !written.hasErrors());
        CHECK(written.metadata->importerVersion == kGltfModelImporterVersion);
        CHECK(written.metadata->assetGuid == asset.legacy.assetGuid);
        CHECK(written.metadata->settings.value("import_scale", 0.0) == 2.5);
        CHECK(written.metadata->subassets.size() ==
            asset.legacy.subassets.size());
        for (size_t index = 0; index < asset.legacy.subassets.size(); ++index) {
            CHECK(written.metadata->subassets[index].guid ==
                asset.legacy.subassets[index].guid);
            CHECK(written.metadata->subassets[index].sourceKey ==
                asset.legacy.subassets[index].sourceKey);
        }

        // The previous sidecar is kept byte for byte.
        const std::filesystem::path backup = assetImporterBackupPath(
            asset.sidecar, kPreviousGltfModelImporterVersion);
        CHECK(result.import.backupPath == backup);
        CHECK(readText(backup) == before);

        // A second upgrade has nothing to do and writes nothing.
        const std::string upgraded = readText(asset.sidecar);
        const AssetImporterUpgradeResult again =
            upgradeAssetImporter(asset.source, asset.importers);
        CHECK(again.status == AssetImporterUpgradeStatus::AlreadyCurrent);
        CHECK(again.import.backupPath.empty());
        CHECK(readText(asset.sidecar) == upgraded);
        return true;
    }

    bool testDryRunWritesNothing() {
        LegacyAsset asset;
        CHECK(asset.create());
        const std::string before = readText(asset.sidecar);
        const AssetImporterUpgradeResult result =
            upgradeAssetImporter(asset.source, asset.importers, true);
        CHECK(result.status == AssetImporterUpgradeStatus::WouldUpgrade);
        CHECK(result.currentVersion == kGltfModelImporterVersion);
        CHECK(readText(asset.sidecar) == before);
        CHECK(!std::filesystem::exists(assetImporterBackupPath(
            asset.sidecar, kPreviousGltfModelImporterVersion)));
        return true;
    }

    bool testRestorePutsThePreviousSidecarBack() {
        LegacyAsset asset;
        CHECK(asset.create());
        const std::string before = readText(asset.sidecar);
        (void)upgradeAssetImporter(asset.source, asset.importers);
        CHECK(readText(asset.sidecar) != before);
        const std::filesystem::path backup =
            restoreAssetImporterBackup(asset.source);
        CHECK(backup == assetImporterBackupPath(
            asset.sidecar, kPreviousGltfModelImporterVersion));
        CHECK(readText(asset.sidecar) == before);
        CHECK(std::filesystem::exists(backup));
        return true;
    }

    bool testFailureLeavesTheSidecarUntouched() {
        // Settings the current importer rejects: nothing may be written.
        {
            LegacyAsset asset;
            CHECK(asset.create());
            asset.legacy.settings["not_a_setting"] = true;
            std::string error;
            CHECK(writeAssetMetadataAtomic(
                asset.sidecar, asset.legacy, error));
            const std::string before = readText(asset.sidecar);
            bool threw = false;
            try {
                (void)upgradeAssetImporter(asset.source, asset.importers);
            }
            catch (const std::exception&) { threw = true; }
            CHECK(threw);
            CHECK(readText(asset.sidecar) == before);
            CHECK(!std::filesystem::exists(assetImporterBackupPath(
                asset.sidecar, kPreviousGltfModelImporterVersion)));
        }
        // No sidecar, and no backup to restore.
        {
            TemporaryDirectory temporary;
            const std::filesystem::path source =
                temporary.path / "model.gltf";
            std::filesystem::copy_file(
                std::filesystem::path(PROJECT_ROOT_DIR) / "tests" / "assets" /
                    "gltf_model_cooker_fixture.gltf",
                source);
            const ImporterRegistry importers =
                createStandardAssetImporterRegistry();
            bool threw = false;
            try { (void)upgradeAssetImporter(source, importers); }
            catch (const std::exception&) { threw = true; }
            CHECK(threw);
            CHECK(!std::filesystem::exists(assetMetadataSidecarPath(source)));
            threw = false;
            try { (void)restoreAssetImporterBackup(source); }
            catch (const std::exception&) { threw = true; }
            CHECK(threw);
        }
        return true;
    }

    bool testLatestImporterVersion() {
        const ImporterRegistry importers =
            createStandardAssetImporterRegistry();
        CHECK(latestImporterVersion(importers, "iridium.gltf-model") ==
            kGltfModelImporterVersion);
        CHECK(!latestImporterVersion(importers, "iridium.no-such-importer"));
        return true;
    }

} // namespace

int main() {
    struct Test { const char* name; bool (*run)(); };
    const Test tests[] = {
        { "upgrade keeps identity and settings",
            testUpgradeKeepsIdentityAndSettings },
        { "dry run writes nothing", testDryRunWritesNothing },
        { "restore puts the previous sidecar back",
            testRestorePutsThePreviousSidecarBack },
        { "failure leaves the sidecar untouched",
            testFailureLeavesTheSidecarUntouched },
        { "latest importer version", testLatestImporterVersion },
    };
    int failures = 0;
    for (const Test& test : tests) {
        const bool passed = test.run();
        std::cout << (passed ? "[pass] " : "[FAIL] ") << test.name << '\n';
        if (!passed) ++failures;
    }
    return failures == 0 ? 0 : 1;
}
