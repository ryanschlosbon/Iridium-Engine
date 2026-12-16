#include "assets/AssetMetadata.h"
#include "assets/cooker/AssetCooker.h"
#include "assets/cooker/CookReceipt.h"
#include "assets/color/CubeLutImporter.h"
#include "assets/cooker/TextFixtureImporter.h"
#include "assets/environment/EnvironmentImporter.h"
#include "assets/model/GltfModelImporter.h"
#include "assets/texture/TextureImporter.h"
#include "core/tasks/TaskSystem.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

namespace {

    using namespace Iridium;

    struct Options {
        std::filesystem::path source;
        std::filesystem::path metadata;
        std::filesystem::path assetRoot;
        std::filesystem::path ddc;
        CookTarget target{
            .platform = "windows-x64",
            .profile = "release",
            .qualityPolicy = "reference",
        };
        // M7.9.1c: --child-artifacts on cooks schema 8 model parents whose
        // texture views are separate DDC children (a different CookKey).
        bool childArtifacts = false;
        // M7.9.4 superseded-edit measurement: request a stop this many
        // milliseconds after the command starts and report how long the cook
        // took to return after it.
        std::optional<uint32_t> cancelAfterMilliseconds;

        [[nodiscard]] std::string featureVersion() const {
            return childArtifacts
                ? withChildArtifacts("m3.2-framework-v3")
                : std::string("m3.2-framework-v3");
        }
    };

    std::optional<Options> parseOptions(int argc, char** argv) {
        Options result;
        for (int index = 1; index < argc; ++index) {
            if (index + 1 >= argc) return std::nullopt;
            const std::string argument = argv[index];
            const std::string value = argv[++index];
            if (argument == "--source") result.source = value;
            else if (argument == "--metadata") result.metadata = value;
            else if (argument == "--asset-root") result.assetRoot = value;
            else if (argument == "--ddc") result.ddc = value;
            else if (argument == "--platform") result.target.platform = value;
            else if (argument == "--profile") result.target.profile = value;
            else if (argument == "--quality") result.target.qualityPolicy = value;
            else if (argument == "--child-artifacts" && (value == "on" || value == "off"))
                result.childArtifacts = value == "on";
            else if (argument == "--cancel-after-ms")
                result.cancelAfterMilliseconds =
                    static_cast<uint32_t>(std::stoul(value));
            else return std::nullopt;
        }
        if (result.source.empty() || result.ddc.empty()) return std::nullopt;
        result.source = std::filesystem::absolute(result.source);
        if (result.metadata.empty()) {
            result.metadata = assetMetadataSidecarPath(result.source);
        } else {
            result.metadata = std::filesystem::absolute(result.metadata);
        }
        if (result.assetRoot.empty()) {
            result.assetRoot = result.source.parent_path();
        } else {
            result.assetRoot = std::filesystem::absolute(result.assetRoot);
        }
        result.ddc = std::filesystem::absolute(result.ddc);
        return result;
    }

    const char* statusName(DdcRequestStatus status) {
        switch (status) {
        case DdcRequestStatus::CacheHit: return "cache-hit";
        case DdcRequestStatus::Built: return "built";
        case DdcRequestStatus::Cancelled: return "cancelled";
        case DdcRequestStatus::Failed: return "failed";
        }
        return "unknown";
    }

    nlohmann::ordered_json diagnosticsJson(
        const std::vector<CookDiagnostic>& diagnostics) {
        nlohmann::ordered_json result = nlohmann::ordered_json::array();
        for (const CookDiagnostic& diagnostic : diagnostics) {
            const char* severity = diagnostic.severity ==
                CookDiagnosticSeverity::Error ? "error" :
                diagnostic.severity == CookDiagnosticSeverity::Warning
                    ? "warning" : "info";
            result.push_back({
                { "severity", severity },
                { "code", diagnostic.code },
                { "field", diagnostic.field },
                { "message", diagnostic.message },
            });
        }
        return result;
    }

} // namespace

int main(int argc, char** argv) {
    // M7R R5b.2: DDC cooks run as Background tasks on the engine task system.
    Iridium::Tasks::TaskSystem tasks;
    const auto options = parseOptions(argc, argv);
    if (!options) {
        std::cerr
            << "Usage: IridiumCookAsset --source path --ddc directory "
               "[--metadata path] [--asset-root path] [--platform name] "
               "[--profile name] [--quality name] [--child-artifacts on|off] "
               "[--cancel-after-ms N]\n";
        return 1;
    }

    try {
        const auto commandStart = std::chrono::steady_clock::now();
        const auto millisecondsSince = [](std::chrono::steady_clock::time_point from) {
            return std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - from).count();
        };
        // The stop lands wherever the cook is at that moment; the report
        // names the last progress stage before it.
        std::stop_source stop;
        std::mutex cancelMutex;
        std::optional<std::chrono::steady_clock::time_point> cancelRequestedAt;
        std::string stageAtCancel;
        std::string lastStage = "start";
        std::jthread canceller;
        if (options->cancelAfterMilliseconds) {
            canceller = std::jthread([&, delay = *options->cancelAfterMilliseconds](
                                         std::stop_token finished) {
                const auto deadline = commandStart + std::chrono::milliseconds(delay);
                while (!finished.stop_requested() &&
                    std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
                if (finished.stop_requested()) return;
                std::lock_guard lock(cancelMutex);
                cancelRequestedAt = std::chrono::steady_clock::now();
                stageAtCancel = lastStage;
                stop.request_stop();
            });
        }
        const auto cancellationJson = [&](nlohmann::ordered_json& output) {
            canceller.request_stop();
            if (canceller.joinable()) canceller.join();
            if (!options->cancelAfterMilliseconds) return;
            std::lock_guard lock(cancelMutex);
            output["cancelAfterMs"] = *options->cancelAfterMilliseconds;
            output["cancelRequested"] = cancelRequestedAt.has_value();
            if (cancelRequestedAt) {
                output["stageAtCancel"] = stageAtCancel;
                output["cancelLatencyMs"] = millisecondsSince(*cancelRequestedAt);
            }
        };
        const auto progressMutex = std::make_shared<std::mutex>();
        const auto logProgress =
            [commandStart, progressMutex, &cancelMutex, &lastStage](
                std::string_view stage,
                uint64_t completed,
                uint64_t total,
                std::string_view detail) {
                const auto elapsedMilliseconds =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() -
                        commandStart).count();
                {
                    std::lock_guard lock(cancelMutex);
                    lastStage = stage;
                }
                std::lock_guard lock(*progressMutex);
                std::cerr << "IRIDIUM_COOK_PROGRESS stage=" << stage;
                if (total != 0) {
                    std::cerr << " completed=" << completed
                        << " total=" << total;
                }
                std::cerr << " elapsed_ms=" << elapsedMilliseconds
                    << " detail=\"" << detail << "\"\n";
                std::cerr.flush();
            };
        logProgress("metadata", 0, 1,
            "Reading asset metadata");
        const AssetMetadataReadResult metadata =
            readAssetMetadata(options->metadata);
        if (!metadata.metadata) {
            nlohmann::ordered_json output{
                { "status", "failed" },
                { "metadataDiagnostics", nlohmann::ordered_json::array() },
            };
            for (const AssetMetadataDiagnostic& diagnostic : metadata.diagnostics) {
                output["metadataDiagnostics"].push_back({
                    { "code", diagnostic.code },
                    { "field", diagnostic.field },
                    { "message", diagnostic.message },
                });
            }
            std::cout << output.dump(2) << '\n';
            return 2;
        }

        std::error_code pathError;
        const std::filesystem::path relativeSource =
            std::filesystem::relative(options->source, options->assetRoot, pathError);
        if (pathError || relativeSource.generic_string().starts_with("..")) {
            throw std::runtime_error("Source must be inside the configured asset root.");
        }
        ImporterRegistry registry;
        registry.registerImporter(std::make_shared<TextFixtureImporter>());
        registry.registerImporter(std::make_shared<TextureImporter>());
        registry.registerImporter(std::make_shared<EnvironmentImporter>());
        registerGltfModelImporters(registry);
        registry.registerImporter(std::make_shared<CubeLutImporter>());   // M9c C5c
        LocalDerivedDataCache cache(options->ddc, tasks);
        logProgress("prepare", 0, 1,
            "Resolving receipt or parsing source and dependencies");
        std::vector<CookDiagnostic> receiptDiagnostics;
        std::optional<PreparedAssetCook> receipt =
            tryPrepareAssetCookFromReceipt(
                registry, cache, options->assetRoot, relativeSource,
                *metadata.metadata, options->target,
                options->featureVersion(), receiptDiagnostics);
        const bool usedReceipt = receipt.has_value();
        auto prepared = std::make_shared<PreparedAssetCook>(usedReceipt
            ? std::move(*receipt)
            : prepareAssetCook(
                registry, options->assetRoot, relativeSource,
                *metadata.metadata, options->target,
                options->featureVersion(), stop.get_token()));
        prepared->diagnostics.insert(prepared->diagnostics.end(),
            receiptDiagnostics.begin(), receiptDiagnostics.end());
        if (!prepared->valid()) {
            const bool cancelled = stop.stop_requested();
            nlohmann::ordered_json output{
                { "status", cancelled ? "cancelled" : "failed" },
                { "diagnostics", diagnosticsJson(prepared->diagnostics) },
            };
            cancellationJson(output);
            std::cout << output.dump(2) << '\n';
            return cancelled ? 3 : 2;
        }

        logProgress("prepare", 1, 1,
            std::string(usedReceipt
                ? "Warm preparation receipt loaded; cook key "
                : "Source preparation complete; cook key ") +
                prepared->cookKey);
        prepared->context.progress =
            [logProgress](const AssetCookContext::Progress& progress) {
                logProgress(progress.stage, progress.completed,
                    progress.total, progress.detail);
            };

        logProgress("ddc", 0, 1,
            "Requesting parent artifact from derived-data cache");
        DdcRequestResult result =
            requestPreparedCook(cache, prepared, stop.get_token()).get();
        logProgress("ddc", 1, 1,
            std::string("Parent artifact request finished: ") +
                statusName(result.status));
        if (result.status == DdcRequestStatus::Built ||
            result.status == DdcRequestStatus::CacheHit) {
            std::vector<CookDiagnostic> receiptStore =
                storePreparedCookReceipt(
                    cache, relativeSource, *prepared);
            result.diagnostics.insert(result.diagnostics.end(),
                receiptStore.begin(), receiptStore.end());
        }
        nlohmann::ordered_json output{
            { "status", statusName(result.status) },
            { "preparation", usedReceipt
                ? "receipt-hit" : "source-parse" },
            { "assetGuid", prepared->assetGuid.toString() },
            { "importer", prepared->importer->descriptor().id },
            { "importerVersion",
                prepared->importer->descriptor().implementationVersion },
            { "settingsSchemaVersion", prepared->settings.schemaVersion },
            { "settingsHash", prepared->settingsHash },
            { "sourceHash", prepared->sourceContentHash },
            { "cookKey", prepared->cookKey },
            { "childArtifacts", options->childArtifacts },
            { "artifactHash", result.blob
                ? nlohmann::json(result.blob->artifactHash) : nlohmann::json(nullptr) },
            { "dependencies", nlohmann::ordered_json::array() },
            { "diagnostics", diagnosticsJson(result.diagnostics) },
        };
        cancellationJson(output);
        for (const AssetDependency& dependency : prepared->resolvedDependencies) {
            output["dependencies"].push_back({
                { "type", static_cast<uint32_t>(dependency.type) },
                { "assetGuid", dependency.assetGuid
                    ? nlohmann::json(dependency.assetGuid->toString())
                    : nlohmann::json(nullptr) },
                { "location", dependency.location },
                { "contentHash", dependency.contentHash },
                { "artifactHash", dependency.artifactHash },
            });
        }
        std::cout << output.dump(2) << '\n';
        return result.status == DdcRequestStatus::Built ||
            result.status == DdcRequestStatus::CacheHit ? 0 : 3;
    } catch (const std::exception& exception) {
        std::cerr << "Asset cook failed: " << exception.what() << '\n';
        return 4;
    }
}
