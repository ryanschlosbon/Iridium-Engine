#include "app/DisplayCalibrationFile.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <system_error>

namespace Iridium {

    namespace {

        using Json = nlohmann::json;
        constexpr int SchemaVersion = 1;

        [[nodiscard]] const char* surroundName(Color::Surround surround) noexcept {
            switch (surround) {
            case Color::Surround::Dark: return "dark";
            case Color::Surround::Dim: return "dim";
            case Color::Surround::Bright: return "bright";
            }
            return "dim";
        }

        [[nodiscard]] const char* surroundModelName(Color::SurroundModel model) noexcept {
            return model == Color::SurroundModel::Bt2390 ? "bt2390" : "appearance";
        }

        [[nodiscard]] std::optional<float> optionalNumber(const Json& object, const char* key) {
            const auto found = object.find(key);
            if (found == object.end() || !found->is_number()) return std::nullopt;
            return found->get<float>();
        }

        [[nodiscard]] std::string stringOr(const Json& object, const char* key) {
            const auto found = object.find(key);
            return found != object.end() && found->is_string() ? found->get<std::string>()
                : std::string();
        }

        [[nodiscard]] DisplayProfile readProfile(const Json& object) {
            DisplayProfile profile;
            profile.name = stringOr(object, "name");
            profile.reportedPeakNits = optionalNumber(object, "reported_peak_nits").value_or(0.0f);
            profile.peakNits = optionalNumber(object, "peak_nits");
            profile.blackNits = optionalNumber(object, "black_nits");
            profile.referenceWhiteNits = optionalNumber(object, "reference_white_nits");
            profile.fullFrameNits = optionalNumber(object, "full_frame_nits");
            const std::string surround = stringOr(object, "surround");
            if (surround == "dark") profile.surround = Color::Surround::Dark;
            else if (surround == "bright") profile.surround = Color::Surround::Bright;
            profile.surroundStrength = optionalNumber(object, "surround_strength").value_or(1.0f);
            if (stringOr(object, "surround_model") == "bt2390")
                profile.surroundModel = Color::SurroundModel::Bt2390;
            return sanitised(std::move(profile));
        }

        [[nodiscard]] Json writeProfile(const DisplayProfile& profile) {
            Json object{
                { "name", profile.name },
                { "reported_peak_nits", profile.reportedPeakNits },
                { "surround", surroundName(profile.surround) },
                { "surround_strength", profile.surroundStrength },
                { "surround_model", surroundModelName(profile.surroundModel) },
            };
            // Unset values are left out, so they keep falling through.
            if (profile.peakNits) object["peak_nits"] = *profile.peakNits;
            if (profile.blackNits) object["black_nits"] = *profile.blackNits;
            if (profile.referenceWhiteNits)
                object["reference_white_nits"] = *profile.referenceWhiteNits;
            if (profile.fullFrameNits) object["full_frame_nits"] = *profile.fullFrameNits;
            return object;
        }

    } // namespace

    std::filesystem::path defaultDisplayCalibrationPath() {
        return std::filesystem::path(PROJECT_ROOT_DIR) / "display.calibration.json";
    }

    bool loadDisplayCalibration(const std::filesystem::path& path,
        DisplayCalibration& calibration, std::string& diagnostic) {
        diagnostic.clear();
        calibration = {};
        std::error_code error;
        if (!std::filesystem::exists(path, error)) return true;
        Json root;
        try {
            std::ifstream stream(path, std::ios::binary);
            root = Json::parse(stream);
        }
        catch (const std::exception& exception) {
            diagnostic = "Display calibration ignored (" + path.string() + "): " +
                exception.what();
            return false;
        }
        if (!root.is_object()) {
            diagnostic = "Display calibration ignored (" + path.string() + "): not a JSON object";
            return false;
        }
        const auto version = root.find("schema_version");
        if (version == root.end() || !version->is_number_integer() ||
            version->get<int>() < 1 || version->get<int>() > SchemaVersion) {
            diagnostic = "Display calibration ignored (" + path.string() +
                "): unsupported schema_version";
            return false;
        }
        const auto displays = root.find("displays");
        if (displays == root.end() || !displays->is_array()) return true;
        for (const Json& entry : *displays) {
            if (!entry.is_object()) continue;
            CalibratedDisplay display;
            display.id = stringOr(entry, "id");
            if (display.id.empty() || calibration.find(display.id) != nullptr) continue;
            display.name = stringOr(entry, "name");
            const auto profiles = entry.find("profiles");
            if (profiles != entry.end() && profiles->is_array()) {
                for (const Json& object : *profiles) {
                    if (!object.is_object()) continue;
                    DisplayProfile profile = readProfile(object);
                    // Names identify profiles: the first of each wins.
                    if (profile.name.empty() || display.find(profile.name) != nullptr) continue;
                    display.profiles.push_back(std::move(profile));
                }
            }
            display.selectedProfile = stringOr(entry, "selected_profile");
            if (display.find(display.selectedProfile) == nullptr) display.selectedProfile.clear();
            calibration.displays.push_back(std::move(display));
        }
        return true;
    }

    bool saveDisplayCalibration(const std::filesystem::path& path,
        const DisplayCalibration& calibration, std::string& diagnostic) {
        diagnostic.clear();
        Json displays = Json::array();
        for (const CalibratedDisplay& display : calibration.displays) {
            Json profiles = Json::array();
            for (const DisplayProfile& profile : display.profiles)
                profiles.push_back(writeProfile(sanitised(profile)));
            displays.push_back(Json{
                { "id", display.id },
                { "name", display.name },
                { "selected_profile", display.selectedProfile },
                { "profiles", std::move(profiles) },
            });
        }
        const Json root{ { "schema_version", SchemaVersion }, { "displays", std::move(displays) } };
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
