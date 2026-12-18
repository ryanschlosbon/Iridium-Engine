#pragma once

#include "app/DisplayCalibration.h"

#include <filesystem>
#include <string>

namespace Iridium {

    // `<repo>/display.calibration.json` (gitignored; per machine).
    [[nodiscard]] std::filesystem::path defaultDisplayCalibrationPath();

    // Replaces `calibration` with the file's contents. Values are clamped to their
    // ranges, and entries without an id or a name are dropped. Returns false (with a
    // diagnostic, leaving `calibration` empty) when the file exists but cannot be
    // read or has a newer schema; a missing file is not an error.
    bool loadDisplayCalibration(const std::filesystem::path& path,
        DisplayCalibration& calibration, std::string& diagnostic);

    // Writes atomically (temporary file, then rename).
    bool saveDisplayCalibration(const std::filesystem::path& path,
        const DisplayCalibration& calibration, std::string& diagnostic);

} // namespace Iridium
