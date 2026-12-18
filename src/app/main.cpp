#include "app/Application.h"
#include "app/ApplicationConfig.h"
#include "app/DisplayCalibrationFile.h"
#include "app/EditorPreferencesFile.h"
#include "app/ProjectSettingsFile.h"
#include "app/cli/ApplicationCliOptions.h"
#include "core/BuildFeatures.h"
#include "core/cli/CliOptionRegistry.h"
// The only preprocessor switch on IRIDIUM_QUALIFICATION (M7R R2.9): OFF builds
// neither compile nor link the qualification library, its flags or its harness.
#if IRIDIUM_QUALIFICATION
#include "qualification/QualificationOptions.h"
#include "qualification/harness/QualificationHarness.h"
#endif
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

int main(int argc, char** argv) {
    try {
        std::vector<std::string_view> arguments;
        arguments.reserve(argc > 1 ? static_cast<size_t>(argc - 1) : 0);
        for (int index = 1; index < argc; ++index) {
            arguments.emplace_back(argv[index]);
        }

        // Runtime, editor and renderer flags, then (qualification builds only)
        // the qualification flags; usage follows the same registry.
        Iridium::ApplicationConfig config{};
        Iridium::Cli::CliOptionRegistry registry;
        Iridium::AppCli::registerApplicationOptions(registry, config);
#if IRIDIUM_QUALIFICATION
        Iridium::QualificationOptions qualification{};
        Iridium::registerQualificationOptions(registry, qualification, config);
#endif
        registry.parse(arguments);
        if (config.showHelp) {
            std::cout << Iridium::applicationUsage(registry);
            return EXIT_SUCCESS;
        }

        // M9.8c: interactive runs start from the persisted Project Settings,
        // then apply the command line again so flags still win. Benchmark and
        // capture runs never read the file (measurement routes stay pinned).
        bool measurementRun = false;
#if IRIDIUM_QUALIFICATION
        measurementRun = !qualification.benchmarkId.empty() ||
            Iridium::capturesFrames(qualification);
#endif
        if (!measurementRun) {
            Iridium::ApplicationConfig persisted{};
            std::string diagnostic;
            const std::filesystem::path settingsPath = Iridium::defaultProjectSettingsPath();
            if (std::filesystem::exists(settingsPath))
                std::cout << "Project settings: " << settingsPath.generic_string() << std::endl;
            if (!Iridium::loadProjectSettings(settingsPath, persisted, diagnostic))
                std::cerr << diagnostic << '\n';
            Iridium::Cli::CliOptionRegistry overrides;
            Iridium::AppCli::registerApplicationOptions(overrides, persisted);
#if IRIDIUM_QUALIFICATION
            Iridium::QualificationOptions reparsed{};
            Iridium::registerQualificationOptions(overrides, reparsed, persisted);
#endif
            overrides.parse(arguments);
            persisted.projectSettingsPath = settingsPath;
            // Per-machine editor preferences (frame-rate limit).
            const std::filesystem::path preferencesPath = Iridium::defaultEditorPreferencesPath();
            if (!Iridium::loadEditorPreferences(preferencesPath, persisted.editorPreferences, diagnostic))
                std::cerr << diagnostic << '\n';
            persisted.editorPreferencesPath = preferencesPath;
            // M9d D2b: per-machine display calibration, unless the command line
            // named a file (which is then read-only). A file that cannot be read is
            // reported and left alone: edits are not saved over it.
            if (persisted.displayCalibrationFile.empty()) {
                const std::filesystem::path calibrationPath =
                    Iridium::defaultDisplayCalibrationPath();
                if (Iridium::loadDisplayCalibration(calibrationPath,
                        persisted.displayCalibration, diagnostic))
                    persisted.displayCalibrationPath = calibrationPath;
                else
                    std::cerr << diagnostic << '\n';
            }
            config = std::move(persisted);
#if IRIDIUM_QUALIFICATION
            qualification = std::move(reparsed);
#endif
        }

        // Qualification builds attach the harness to every run. Without
        // qualification flags it only prints the IRIDIUM_* startup and run-metric
        // lines; production code never depends on it (M7R R2.6).
        std::unique_ptr<Iridium::IFrameObserver> observer;
#if IRIDIUM_QUALIFICATION
        observer = Iridium::createQualificationHarness(qualification);
#endif
        Iridium::Application app(std::move(config), observer.get());
        app.run();
    }
    catch (const std::exception& e) {
        std::cerr << "Fatal Error: " << e.what() << std::endl;
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
