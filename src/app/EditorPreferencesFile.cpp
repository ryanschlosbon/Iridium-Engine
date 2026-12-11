#include "app/EditorPreferencesFile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <system_error>

namespace Iridium {

    namespace {
        using Json = nlohmann::json;
        constexpr int SchemaVersion = 1;
    }

    std::filesystem::path defaultEditorPreferencesPath() {
        return std::filesystem::path(PROJECT_ROOT_DIR) / "editor.preferences.json";
    }

    bool loadEditorPreferences(const std::filesystem::path& path, EditorPreferences& preferences,
        std::string& diagnostic) {
        diagnostic.clear();
        std::error_code error;
        if (!std::filesystem::exists(path, error)) return true;
        Json root;
        try {
            std::ifstream stream(path, std::ios::binary);
            root = Json::parse(stream);
        }
        catch (const std::exception& exception) {
            diagnostic = "Editor preferences ignored (" + path.string() + "): " + exception.what();
            return false;
        }
        if (!root.is_object()) {
            diagnostic = "Editor preferences ignored (" + path.string() + "): not a JSON object";
            return false;
        }
        const auto limit = root.find("frame_rate_limit");
        if (limit != root.end() && limit->is_object()) {
            if (const auto enabled = limit->find("enabled");
                enabled != limit->end() && enabled->is_boolean())
                preferences.frameRateLimitEnabled = enabled->get<bool>();
            if (const auto fps = limit->find("frames_per_second");
                fps != limit->end() && fps->is_number()) {
                const double value = fps->get<double>();
                preferences.frameRateLimit = static_cast<uint32_t>(std::clamp(value,
                    static_cast<double>(EditorPreferences::MinimumFrameRateLimit),
                    static_cast<double>(EditorPreferences::MaximumFrameRateLimit)));
            }
        }
        return true;
    }

    bool saveEditorPreferences(const std::filesystem::path& path, const EditorPreferences& preferences,
        std::string& diagnostic) {
        diagnostic.clear();
        const Json root{
            { "schema_version", SchemaVersion },
            { "frame_rate_limit", { { "enabled", preferences.frameRateLimitEnabled },
                { "frames_per_second", preferences.frameRateLimit } } },
        };
        std::filesystem::path temporary = path;
        temporary += ".tmp";
        {
            std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
            if (!stream) {
                diagnostic = "Could not write " + temporary.string();
                return false;
            }
            stream << root.dump(2) << '\n';
            if (!stream) {
                diagnostic = "Could not write " + temporary.string();
                return false;
            }
        }
        std::error_code error;
        std::filesystem::rename(temporary, path, error);
        if (error) {
            diagnostic = "Could not replace " + path.string() + ": " + error.message();
            return false;
        }
        return true;
    }

} // namespace Iridium
