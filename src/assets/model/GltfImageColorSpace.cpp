#include "assets/model/GltfImageColorSpace.h"

#include "assets/model/GltfImporterInternal.h"
#include "assets/texture/TextureSourceColor.h"

#include <algorithm>
#include <string>

namespace Iridium::gltf_import {

    namespace {

        constexpr const char* SettingsKey = "texture_color_spaces";

        // Inputs whose shader code reads ACEScg texels (the packed feature bits of
        // MaterialCompiler.h). Every other colour input is stored in Rec.709, which
        // keeps its primaries right and clips what Rec.709 cannot hold.
        [[nodiscard]] bool storesAcesCg(SourceTextureSemantic semantic) noexcept {
            return semantic == SourceTextureSemantic::BaseColor ||
                semantic == SourceTextureSemantic::Emissive ||
                semantic == SourceTextureSemantic::Diffuse;
        }

        [[nodiscard]] bool isRec709Srgb(const TextureGamutSettings& gamut) noexcept {
            return gamut.source == TextureColorGamut::Rec709 && gamut.sourceGamma == 0.0f;
        }

    } // namespace

    std::optional<nlohmann::json> normalizeTextureColorSpaces(const nlohmann::json& value,
        std::vector<CookDiagnostic>& diagnostics) {
        const std::string root = std::string("/") + SettingsKey;
        if (!value.is_object()) {
            addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                "GLTF_TEXTURE_COLOR_SPACES_TYPE", root,
                "Texture colour spaces must be an object keyed by image GUID; it was ignored.");
            return std::nullopt;
        }
        nlohmann::json normalized = nlohmann::json::object();
        for (const auto& [guidText, choice] : value.items()) {
            const std::string field = root + "/" + guidText;
            const std::optional<AssetGuid> guid = AssetGuid::parse(guidText);
            if (!guid || guid->isNil()) {
                addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                    "GLTF_TEXTURE_COLOR_SPACE_TARGET", field,
                    "Texture colour space target is not a non-nil stable GUID and was ignored.");
                continue;
            }
            const std::string name = choice.is_string() ? choice.get<std::string>()
                : std::string();
            if (name == "srgb") continue;   // the default: keeps the cook key
            const bool known = name == "from-file" || name == "display-p3" ||
                name == "rec2020" || name == "acescg";
            if (!known) {
                addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                    "GLTF_TEXTURE_COLOR_SPACE_UNKNOWN", field,
                    "Unknown texture colour space was ignored (sRGB is used).");
                continue;
            }
            normalized[guid->toString()] = name;
        }
        if (normalized.empty()) return std::nullopt;
        return normalized;
    }

    TextureGamutSettings imageColorGamut(const nlohmann::json& modelSettings,
        const AssetGuid& imageGuid, std::span<const std::byte> imageBytes,
        SourceTextureSemantic semantic, std::string_view imageKey,
        std::vector<AssetGuid>& reported, std::vector<CookDiagnostic>& diagnostics) {
        std::string choice = "srgb";
        if (const auto spaces = modelSettings.find(SettingsKey);
            spaces != modelSettings.end() && spaces->is_object()) {
            if (const auto found = spaces->find(imageGuid.toString());
                found != spaces->end() && found->is_string())
                choice = found->get<std::string>();
        }
        const bool firstReport =
            std::find(reported.begin(), reported.end(), imageGuid) == reported.end();
        const auto report = [&](CookDiagnosticSeverity severity, const char* code,
                std::string message) {
            if (!firstReport) return;
            addDiagnostic(diagnostics, severity, code, std::string(imageKey), std::move(message));
        };

        TextureGamutSettings gamut;
        if (choice == "srgb") {
            // glTF's rule. Say so when the file declares something wider, so the user
            // can decide.
            const TextureSourceColorInfo info = probeTextureSourceColor(imageBytes);
            if (info.usable && !isRec709Srgb(info.gamut)) {
                report(CookDiagnosticSeverity::Info, "GLTF_IMAGE_COLOR_PROFILE_IGNORED",
                    "The image declares " + info.description + ". glTF says embedded colour "
                    "information is ignored, so it is read as sRGB. Set its colour space to "
                    "\"From file\" in the model's import settings to use it.");
            }
        }
        else if (choice == "from-file") {
            const TextureSourceColorInfo info = probeTextureSourceColor(imageBytes);
            if (info.usable) {
                gamut = info.gamut;
                if (!info.note.empty())
                    report(CookDiagnosticSeverity::Info, "GLTF_IMAGE_COLOR_PROFILE_NOTE",
                        info.description + ": " + info.note);
            }
            else {
                report(CookDiagnosticSeverity::Warning, "GLTF_IMAGE_COLOR_PROFILE_UNUSABLE",
                    info.origin == TextureSourceColorInfo::Origin::None
                        ? std::string("The image declares no colour space; it is read as sRGB.")
                        : info.description + " cannot be used (" + info.note +
                            "); the image is read as sRGB.");
            }
        }
        else if (const std::optional<TextureColorGamut> named = parseTextureColorGamut(choice)) {
            gamut.source = *named;
        }
        if (firstReport) reported.push_back(imageGuid);
        if (isRec709Srgb(gamut)) return {};
        gamut.storage = storesAcesCg(semantic) ? TextureColorGamut::AcesCg
            : TextureColorGamut::Rec709;
        return gamut;
    }

    nlohmann::json textureGamutSettingsJson(const TextureGamutSettings& gamut) {
        nlohmann::json block{
            { "source", textureColorGamutName(gamut.source) },
            { "storage", textureColorGamutName(gamut.storage) },
        };
        if (gamut.source == TextureColorGamut::Custom)
            block["source_to_xyz_d50"] = gamut.sourceToXyzD50;
        if (gamut.sourceGamma != 0.0f) block["source_gamma"] = gamut.sourceGamma;
        return block;
    }

} // namespace Iridium::gltf_import
