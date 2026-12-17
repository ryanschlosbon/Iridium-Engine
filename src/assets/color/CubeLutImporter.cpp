#include "assets/color/CubeLutImporter.h"

#include "assets/color/ColorLutProduct.h"
#include "renderer/color/ColorLut.h"

#include <string>

namespace Iridium {

    namespace {

        [[nodiscard]] std::string_view asText(std::span<const std::byte> bytes) {
            return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
        }

        void addError(std::vector<CookDiagnostic>& diagnostics, std::string code,
            std::string field, std::string message) {
            diagnostics.push_back({ .code = std::move(code), .field = std::move(field),
                .message = std::move(message) });
        }

    } // namespace

    const ImporterDescriptor& CubeLutImporter::descriptor() const noexcept {
        static const ImporterDescriptor descriptor{
            .id = "iridium.color-lut.cube",
            .implementationVersion = 1,
            .currentSettingsSchemaVersion = 1,
            .assetTypes = { std::string(kColorLutAssetType) },
            .extensions = { ".cube" },
        };
        return descriptor;
    }

    ImportProbeResult CubeLutImporter::probe(const std::filesystem::path& relativePath,
        std::span<const std::byte> sourceBytes) const {
        (void)relativePath;
        // A .cube file is text with a size keyword; the parser checks the rest.
        const std::string_view text = asText(sourceBytes);
        return text.find("LUT_3D_SIZE") != std::string_view::npos ||
            text.find("LUT_1D_SIZE") != std::string_view::npos
            ? ImportProbeResult::Supported : ImportProbeResult::Unsupported;
    }

    NormalizedImportSettings CubeLutImporter::normalizeSettings(
        uint32_t sourceSchemaVersion, const nlohmann::json& settings, bool strict) const {
        NormalizedImportSettings result;
        result.schemaVersion = descriptor().currentSettingsSchemaVersion;
        if (!settings.is_object() || sourceSchemaVersion > 1) {
            addError(result.diagnostics, "COLOR_LUT_SETTINGS", "settings",
                "Look LUT settings must be a schema-1 object.");
            return result;
        }
        result.values = nlohmann::json{ { "input_space", "acescct" } };
        for (const auto& [key, value] : settings.items()) {
            if (key == "input_space") {
                if (!value.is_string() || value.get<std::string>() != "acescct")
                    addError(result.diagnostics, "COLOR_LUT_INPUT_SPACE", "input_space",
                        "Look LUTs are applied in ACEScct (input_space: acescct).");
                continue;
            }
            result.diagnostics.push_back({
                .severity = strict ? CookDiagnosticSeverity::Error
                    : CookDiagnosticSeverity::Warning,
                .code = "COLOR_LUT_SETTINGS_UNKNOWN",
                .field = key,
                .message = "Unknown look LUT setting.",
            });
        }
        if (result.valid()) {
            CanonicalSettingsResult canonical = canonicalizeSettings(result.values);
            result.canonicalBytes = std::move(canonical.bytes);
            result.diagnostics.insert(result.diagnostics.end(),
                canonical.diagnostics.begin(), canonical.diagnostics.end());
        }
        return result;
    }

    ParsedSourceAsset CubeLutImporter::parse(const ImportSource& input,
        const NormalizedImportSettings& settings) const {
        ParsedSourceAsset result;
        if (!settings.valid()) {
            addError(result.diagnostics, "COLOR_LUT_SETTINGS_NOT_NORMALIZED", "settings",
                "The .cube source cannot parse with invalid settings.");
            return result;
        }
        // Validate now (the catalog reports a broken file at import); the cook parses
        // the kept bytes again.
        const Color::CubeLutParseResult parsed = Color::parseCubeLut(asText(input.bytes));
        if (!parsed.lut) {
            addError(result.diagnostics, "COLOR_LUT_PARSE", input.relativePath.generic_string(),
                ".cube: " + parsed.error);
            return result;
        }
        if (!input.metadataOnly) result.documentBytes.assign(input.bytes.begin(), input.bytes.end());
        return result;
    }

    CookProduct CubeLutImporter::cook(const ParsedSourceAsset& source,
        const NormalizedImportSettings& settings, const CookTarget& target,
        const AssetCookContext& context, std::stop_token stopToken) const {
        (void)target;
        (void)context;
        CookProduct result{ .artifactType = std::string(kColorLutAssetType),
            .artifactSchemaVersion = kCookedColorLutSchemaVersion };
        if (stopToken.stop_requested()) {
            addError(result.diagnostics, "COLOR_LUT_COOK_CANCELLED", "/", "Cook cancelled.");
            return result;
        }
        if (hasCookErrors(source.diagnostics) || !settings.valid()) {
            addError(result.diagnostics, "COLOR_LUT_COOK_INPUT", "/",
                "Look LUT cook input is invalid.");
            return result;
        }
        const Color::CubeLutParseResult parsed =
            Color::parseCubeLut(asText(source.documentBytes));
        if (!parsed.lut) {
            addError(result.diagnostics, "COLOR_LUT_PARSE", "/", ".cube: " + parsed.error);
            return result;
        }
        return makeCookedColorLutProduct(*parsed.lut);
    }

} // namespace Iridium
