#pragma once

#include "editor/EditorPreferences.h"

#include <filesystem>
#include <string>

namespace Iridium {

    // `<repo>/editor.preferences.json` (gitignored; per machine).
    [[nodiscard]] std::filesystem::path defaultEditorPreferencesPath();

    // Applies the file's values to `preferences`. Missing or mistyped fields
    // keep their current values and out-of-range limits are clamped. Returns
    // false (with a diagnostic) when the file exists but cannot be read; a
    // missing file is not an error.
    bool loadEditorPreferences(const std::filesystem::path& path, EditorPreferences& preferences,
        std::string& diagnostic);

    // Writes atomically (temporary file, then rename).
    bool saveEditorPreferences(const std::filesystem::path& path, const EditorPreferences& preferences,
        std::string& diagnostic);

} // namespace Iridium
