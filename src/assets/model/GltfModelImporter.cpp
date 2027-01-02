#include "assets/model/GltfModelImporter.h"

#include "assets/model/ModelClusterProduct.h"
#include "assets/model/GltfImageColorSpace.h"
#include "assets/model/GltfImporterInternal.h"
#include "assets/model/GltfParsedIntermediate.h"
#include "assets/model/GltfModelLodCache.h"

#include "assets/AssetSourceValidation.h"
#include "assets/cooker/CookKey.h"
#include "assets/cooker/LocalDerivedDataCache.h"
#include "core/tasks/TaskSystem.h"
#include "assets/model/ModelProduct.h"
#include "assets/model/ModelLodGenerator.h"
#include "assets/texture/TextureImporter.h"
#include "assets/texture/TextureProduct.h"
#include "material/MaterialCompiler.h"
#include "material/MaterialAuthoringPatch.h"
#include "material/MaterialTangentGeneration.h"
#include "material/SourceMaterial.h"
#include "utils/Sha256.h"

#include <fastgltf/core.hpp>
#include <fastgltf/glm_element_traits.hpp>
#include <fastgltf/tools.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Iridium {

    using namespace gltf_import;

    namespace {

        // The cluster builder's settings for a normalized settings object.
        // M8b.8: coverage is preserved on every primitive when
        // cluster_preserve_coverage is set, and by default on double-sided
        // primitives (foliage, grass, cards), which thin out otherwise.
        ModelClusterBuildSettings clusterBuildSettings(const nlohmann::json& values,
                bool doubleSided = false) {
            ModelClusterBuildSettings settings{};
            if (values.value("cluster_triangles_64", false)) {
                settings.maxTriangles = 64;
                settings.maxVertices = 64;
            }
            if (values.value("cluster_keep_source_vertices", false))
                settings.updateVertices = 0;
            if (values.value("cluster_preserve_coverage", false) ||
                    (doubleSided && values.value("cluster_thin_coverage", true)))
                settings.preserveCoverage = 2;
            return settings;
        }

        bool usableDirection(
            const glm::vec3& value) {
            const float lengthSquared =
                glm::dot(value, value);
            return std::isfinite(lengthSquared) &&
                lengthSquared >
                    MaterialNormalEpsilon;
        }

        void repairPrimitiveNormals(
            std::span<WorkingVertex> vertices,
            std::span<const uint32_t> indices,
            bool replaceAll) {
            std::vector<glm::vec3> accumulated(
                vertices.size(), glm::vec3(0.0f));
            for (size_t triangle = 0;
                triangle + 2 < indices.size();
                triangle += 3) {
                const uint32_t a =
                    indices[triangle];
                const uint32_t b =
                    indices[triangle + 1];
                const uint32_t c =
                    indices[triangle + 2];
                const glm::vec3 face =
                    glm::cross(
                        vertices[b].pos -
                            vertices[a].pos,
                        vertices[c].pos -
                            vertices[a].pos);
                if (!usableDirection(face)) {
                    continue;
                }
                accumulated[a] += face;
                accumulated[b] += face;
                accumulated[c] += face;
            }
            for (size_t index = 0;
                index < vertices.size();
                ++index) {
                if (!replaceAll &&
                    usableDirection(
                        vertices[index].normal)) {
                    continue;
                }
                vertices[index].normal =
                    usableDirection(accumulated[index])
                    ? glm::normalize(
                        accumulated[index])
                    : glm::vec3(
                        0.0f, 1.0f, 0.0f);
            }
        }

        std::vector<std::byte> hexDecode(std::string_view text) {
            if (text.size() % 2 != 0) {
                throw std::runtime_error(
                    "Hex-encoded compiled material has odd length.");
            }
            const auto nibble = [](char value) -> uint8_t {
                if (value >= '0' && value <= '9') {
                    return static_cast<uint8_t>(value - '0');
                }
                if (value >= 'a' && value <= 'f') {
                    return static_cast<uint8_t>(
                        value - 'a' + 10);
                }
                throw std::runtime_error(
                    "Hex-encoded compiled material is invalid.");
            };
            std::vector<std::byte> result(text.size() / 2);
            for (size_t index = 0; index < result.size(); ++index) {
                result[index] = static_cast<std::byte>(
                    (nibble(text[index * 2]) << 4) |
                    nibble(text[index * 2 + 1]));
            }
            return result;
        }

        AssetGuid connectedPrimitiveGuid(const AssetGuid& sourcePrimitiveGuid,
            uint32_t sourceTriangleSeed) {
            std::array<std::byte, 20> identity{};
            std::memcpy(identity.data(), sourcePrimitiveGuid.bytes().data(), 16);
            for (uint32_t byte = 0; byte < 4; ++byte) {
                identity[16 + byte] = static_cast<std::byte>(
                    (sourceTriangleSeed >> (byte * 8)) & 0xffu);
            }
            const std::vector<std::byte> digest = hexDecode(sha256(identity));
            AssetGuid::Bytes bytes = sourcePrimitiveGuid.bytes();
            for (size_t index = 6; index < bytes.size(); ++index) {
                bytes[index] = std::to_integer<uint8_t>(digest[index - 6]);
            }
            bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0fu) | 0x70u);
            bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3fu) | 0x80u);
            return AssetGuid(bytes);
        }

        bool transparentConnectedWork(ModelCoverage coverage,
            TransparencyClass resolvedClass) {
            return coverage == ModelCoverage::Transparent ||
                resolvedClass == TransparencyClass::SortedSurface ||
                resolvedClass == TransparencyClass::ThinGlass ||
                resolvedClass == TransparencyClass::LayeredGlass ||
                resolvedClass == TransparencyClass::WeightedOit;
        }

        std::vector<uint32_t> canonicalTriangleIndices(
            fastgltf::PrimitiveType topology,
            std::span<const uint32_t> source) {
            std::vector<uint32_t> result;
            switch (topology) {
            case fastgltf::PrimitiveType::Triangles:
                if (source.size() % 3 != 0) {
                    throw std::runtime_error(
                        "Triangle primitive index count is not divisible by three.");
                }
                result.assign(source.begin(), source.end());
                break;
            case fastgltf::PrimitiveType::TriangleStrip:
                if (source.size() < 3) {
                    throw std::runtime_error(
                        "Triangle strip contains fewer than three indices.");
                }
                result.reserve((source.size() - 2) * 3);
                for (size_t index = 2; index < source.size(); ++index) {
                    const uint32_t a = source[index - 2];
                    const uint32_t b = source[index - 1];
                    const uint32_t c = source[index];
                    if (a == b || b == c || a == c) continue;
                    if ((index & 1u) == 0) {
                        result.insert(result.end(), { a, b, c });
                    } else {
                        result.insert(result.end(), { b, a, c });
                    }
                }
                break;
            case fastgltf::PrimitiveType::TriangleFan:
                if (source.size() < 3) {
                    throw std::runtime_error(
                        "Triangle fan contains fewer than three indices.");
                }
                result.reserve((source.size() - 2) * 3);
                for (size_t index = 2; index < source.size(); ++index) {
                    const uint32_t a = source[0];
                    const uint32_t b = source[index - 1];
                    const uint32_t c = source[index];
                    if (a == b || b == c || a == c) continue;
                    result.insert(result.end(), { a, b, c });
                }
                break;
            default:
                throw std::runtime_error(
                    "The cooked production model path currently requires triangle topology.");
            }
            if (result.empty()) {
                throw std::runtime_error(
                    "Primitive canonicalization produced no triangles.");
            }
            return result;
        }

        std::optional<AssetGuid> subassetGuid(
            const AssetCookContext& context, std::string_view sourceKey) {
            const auto found = std::ranges::find_if(context.subassets,
                [sourceKey](const SubassetMetadata& subasset) {
                    return subasset.sourceKey == sourceKey;
                });
            return found == context.subassets.end()
                ? std::nullopt : std::optional(found->guid);
        }

        std::optional<TransparencyClass> transparencyClassSetting(
            std::string_view value) {
            if (value == "auto") return TransparencyClass::Auto;
            if (value == "alpha_clip") return TransparencyClass::AlphaClip;
            if (value == "sorted_surface") return TransparencyClass::SortedSurface;
            if (value == "thin_glass") return TransparencyClass::ThinGlass;
            if (value == "layered_glass") return TransparencyClass::LayeredGlass;
            if (value == "weighted_oit") return TransparencyClass::WeightedOit;
            return std::nullopt;
        }

        std::optional<TransparencyQuality> transparencyQualitySetting(
            std::string_view value) {
            if (value == "ordinary2") return TransparencyQuality::Ordinary2;
            if (value == "hero4") return TransparencyQuality::Hero4;
            if (value == "cinematic8") return TransparencyQuality::Cinematic8;
            return std::nullopt;
        }

        const char* transparencyClassSettingName(
            TransparencyClass value) {
            switch (value) {
            case TransparencyClass::Auto: return "auto";
            case TransparencyClass::AlphaClip: return "alpha_clip";
            case TransparencyClass::SortedSurface: return "sorted_surface";
            case TransparencyClass::ThinGlass: return "thin_glass";
            case TransparencyClass::LayeredGlass: return "layered_glass";
            case TransparencyClass::WeightedOit: return "weighted_oit";
            case TransparencyClass::None: break;
            }
            return "auto";
        }

        TransparencyPolicyV1 normalizedTransparencyPolicy(
            const Json& value) {
            TransparencyPolicyV1 result;
            result.requestedClass = transparencyClassSetting(
                value.at("class").get<std::string>()).value_or(
                    TransparencyClass::Auto);
            result.quality = transparencyQualitySetting(
                value.at("quality").get<std::string>()).value_or(
                    TransparencyQuality::Ordinary2);
            result.priority = value.at("priority").get<int32_t>();
            result.thinSheetThicknessMeters =
                value.at("thin_sheet_thickness_m").get<float>();
            return result;
        }

        std::optional<TransparencyPolicyV1> transparencyPolicyFor(
            const NormalizedImportSettings& settings,
            const AssetGuid& guid) {
            const Json& policies =
                settings.values.at("transparency_policies");
            const auto found = policies.find(guid.toString());
            if (found == policies.end()) return std::nullopt;
            return normalizedTransparencyPolicy(*found);
        }

        ModelCoverage coverageFromInteger(uint32_t value) {
            if (value > static_cast<uint32_t>(ModelCoverage::Transparent)) {
                throw std::runtime_error("Parsed material coverage is invalid.");
            }
            return static_cast<ModelCoverage>(value);
        }

        TextureSemantic cookedTextureSemantic(
            SourceTextureSemantic semantic) {
            switch (semantic) {
            case SourceTextureSemantic::BaseColor:
            case SourceTextureSemantic::Emissive:
            case SourceTextureSemantic::Diffuse:
            case SourceTextureSemantic::SheenColor:
            case SourceTextureSemantic::SpecularColor:
            case SourceTextureSemantic::DiffuseTransmissionColor:
                return TextureSemantic::Color;
            case SourceTextureSemantic::Normal:
            case SourceTextureSemantic::ClearcoatNormal:
                return TextureSemantic::Normal;
            default:
                // Preserve packed channels. Scalar block formats cannot represent
                // metallic/roughness or other multi-channel source uses.
                return TextureSemantic::Data;
            }
        }

        const char* textureSemanticSetting(
            TextureSemantic semantic) {
            switch (semantic) {
            case TextureSemantic::Color: return "color";
            case TextureSemantic::Normal: return "normal";
            case TextureSemantic::Scalar: return "scalar";
            case TextureSemantic::HdrColor: return "hdr_color";
            case TextureSemantic::Data: return "data";
            }
            return "data";
        }

        bool progressCheckpoint(
            uint64_t completed,
            uint64_t total,
            uint64_t checkpointCount) noexcept {
            if (completed == 0 || completed >= total || total == 0) {
                return true;
            }
            const uint64_t interval = (std::max)(
                uint64_t{ 1 }, total / checkpointCount);
            return completed == 1 || completed % interval == 0;
        }

    } // namespace

    const ImporterDescriptor& GltfModelImporter::descriptor() const noexcept {
        static const ImporterDescriptor descriptor{
            .id = "iridium.gltf-model",
            .implementationVersion = kGltfModelImporterVersion,
            .currentSettingsSchemaVersion = 2,
            .assetTypes = { "iridium.model" },
            .extensions = { ".gltf", ".glb" },
            .pinnedTools = {
                { gltf_import::kFastgltfToolId,
                    gltf_import::kFastgltfToolContentHash },
                { kDirectXTexCodecId, kDirectXTexCodecContentHash },
                { kBc7eCodecId, kBc7eCodecContentHash },
                { kTextureProcessingToolId, kTextureProcessingContentHash },
            },
        };
        static const ImporterDescriptor legacyDescriptor{
            .id = "iridium.gltf-model",
            .implementationVersion = kPreviousGltfModelImporterVersion,
            .currentSettingsSchemaVersion = 2,
            .assetTypes = { "iridium.model" },
            .extensions = { ".gltf", ".glb" },
            .pinnedTools = {
                { gltf_import::kFastgltfToolId,
                    gltf_import::kFastgltfToolContentHash },
                { kDirectXTexCodecId, kDirectXTexCodecContentHash },
                { kBc7eCodecId, kBc7eCodecContentHash },
                { kTextureProcessingToolId, kTextureProcessingContentHash },
            },
        };
        return revision_ == GltfModelImporterRevision::LegacyLod0V7
            ? legacyDescriptor : descriptor;
    }

    ImportProbeResult GltfModelImporter::probe(
        const std::filesystem::path& relativePath,
        std::span<const std::byte> sourceBytes) const {
        if (revision_ == GltfModelImporterRevision::LegacyLod0V7)
            return ImportProbeResult::Unsupported;
        std::string extension = relativePath.extension().generic_string();
        std::ranges::transform(extension, extension.begin(),
            [](unsigned char value) {
                return static_cast<char>(std::tolower(value));
            });
        if (extension != ".gltf" && extension != ".glb") {
            return ImportProbeResult::Unsupported;
        }
        try {
            const auto root = sourceJson(sourceBytes);
            const auto asset = root.find("asset");
            return asset != root.end() && asset->is_object()
                ? ImportProbeResult::Supported
                : ImportProbeResult::Unsupported;
        } catch (...) {
            return ImportProbeResult::Unsupported;
        }
    }

    NormalizedImportSettings GltfModelImporter::normalizeSettings(
        uint32_t sourceSchemaVersion, const nlohmann::json& settings,
        bool strict) const {
        NormalizedImportSettings result;
        result.schemaVersion = descriptor().currentSettingsSchemaVersion;
        if ((sourceSchemaVersion != 1 && sourceSchemaVersion != 2) ||
            !settings.is_object()) {
            addError(result.diagnostics, "GLTF_SETTINGS_SCHEMA", "/",
                "glTF model settings must use object schema 1 or 2.");
            return result;
        }
        result.values = {
            { "bake_node_transforms", true },
            { "generate_lods", false },
            { "generate_missing_tangents", true },
            { "import_scale", 1.0 },
            { "preserve_rt_geometry", true },
            { "recalculate_normals", false },
            { "recalculate_tangents", false },
            { "reverse_winding", false },
            { "transparency_execution_mode", sourceSchemaVersion == 1
                ? "legacy_two_bucket" : "classified" },
            { "transparency_policies", Json::object() },
        };
        std::set<std::string> known{
            "bake_node_transforms",
            "generate_lods",
            "generate_clusters",
            // M8.8 candidate: clusters of at most 64 triangles and 64 vertices
            // instead of 128 (absent by default, so cook keys do not move).
            "cluster_triangles_64",
            // M8b.3 (ADR-0021): every DAG level keeps the source's vertices
            // exactly, instead of positions and normals fitted to the level
            // (absent by default).
            "cluster_keep_source_vertices",
            // M8b.5: thin, disconnected geometry (grass, leaves, wires) keeps
            // its covered area as it is simplified: what survives grows
            // (absent by default; wrong for ordinary surfaces).
            "cluster_preserve_coverage",
            // M8b.8: the same for double-sided primitives only (on by
            // default; false turns it off).
            "cluster_thin_coverage",
            // M8b.5: with generate_lods and generate_clusters, a clustered
            // primitive's indexed LOD chain is cut from its cluster DAG, so
            // both geometry paths simplify alike; true keeps the separate
            // LOD generator for it instead (absent by default).
            "cluster_separate_lods",
            // Derived below from the cluster builder; a stored value (a
            // sidecar written from normalized settings) is replaced.
            "cluster_builder",
            "lod_allow_boundary_collapse",
            "lod_split_boundary_fans",
            "lod_transactional_orientation",
            "lod_transactional_topology",
            "generate_missing_tangents",
            "import_scale",
            "preserve_rt_geometry",
            "recalculate_normals",
            "recalculate_tangents",
            "reverse_winding",
            "specular_antialiasing",
            "transparency_execution_mode",
            "transparency_policies",
            "material_overrides",
            "texture_color_spaces",
        };
        if (revision_ == GltfModelImporterRevision::LegacyLod0V7) {
            known.erase("material_overrides");
            result.values.erase("generate_lods");
            known.erase("generate_lods");
            known.erase("generate_clusters");
            known.erase("cluster_triangles_64");
            known.erase("cluster_keep_source_vertices");
            known.erase("cluster_separate_lods");
            known.erase("cluster_preserve_coverage");
            known.erase("cluster_thin_coverage");
            known.erase("cluster_builder");
            known.erase("lod_allow_boundary_collapse");
            known.erase("lod_split_boundary_fans");
            known.erase("lod_transactional_orientation");
            known.erase("lod_transactional_topology");
        }
        for (const auto& [key, value] : settings.items()) {
            if (!known.contains(key)) {
                addDiagnostic(result.diagnostics,
                    strict ? CookDiagnosticSeverity::Error
                           : CookDiagnosticSeverity::Warning,
                    "GLTF_SETTINGS_UNKNOWN", "/" + key,
                    strict
                        ? "Strict cooking rejects unknown glTF model settings."
                        : "Unknown glTF model setting is ignored.");
                continue;
            }
            if (key == "material_overrides") {
                try {
                    if (!value.is_object()) throw std::runtime_error("Expected GUID-keyed material overrides");
                    for (const auto& [guidText, patch] : value.items()) {
                        const auto guid = AssetGuid::parse(guidText);
                        if (!guid || guid->isNil()) throw std::runtime_error("Material override requires a stable GUID");
                        validateMaterialAuthoringPatch(patch);
                    }
                    // Absent/empty edits retain historical cook keys.
                    if (!value.empty()) result.values[key] = value;
                } catch (const std::exception& error) {
                    addError(result.diagnostics, "GLTF_MATERIAL_OVERRIDE_INVALID", "/" + key, error.what());
                }
                continue;
            }
            if (key == "texture_color_spaces") {
                // M9d D3: only entries that change something are kept, so a model
                // without an override keeps its cook key.
                if (std::optional<nlohmann::json> normalized =
                        gltf_import::normalizeTextureColorSpaces(value, result.diagnostics))
                    result.values[key] = std::move(*normalized);
                continue;
            }
            if (key == "specular_antialiasing") {
                // M7.9.2f: absent means enabled at strength one; an absent
                // or empty setting keeps the model's cook key.
                if (std::optional<nlohmann::json> normalized =
                        gltf_import::normalizeSpecularAntialiasing(
                            value, result.diagnostics);
                    normalized && !normalized->empty()) {
                    result.values[key] = std::move(*normalized);
                }
                continue;
            }
            if (key == "import_scale") {
                if (!value.is_number()) {
                    addError(result.diagnostics,
                        "GLTF_SETTINGS_TYPE",
                        "/" + key,
                        "glTF import scale must be numeric.");
                    continue;
                }
                const double scale =
                    value.get<double>();
                if (!std::isfinite(scale) ||
                    scale < 1.0e-6 ||
                    scale > 1.0e6) {
                    addError(result.diagnostics,
                        "GLTF_IMPORT_SCALE_RANGE",
                        "/" + key,
                        "glTF import scale must be finite and between 0.000001 and 1000000.");
                    continue;
                }
                result.values[key] = scale;
                continue;
            }
            if (key == "transparency_execution_mode") {
                const char* safeMode = sourceSchemaVersion == 1
                    ? "legacy_two_bucket" : "classified";
                if (!value.is_string()) {
                    addDiagnostic(result.diagnostics,
                        CookDiagnosticSeverity::Warning,
                        "GLTF_TRANSPARENCY_EXECUTION_UNKNOWN",
                        "/" + key,
                        std::string("Unknown transparency execution mode was normalized to ") +
                            safeMode + ".");
                    continue;
                }
                const std::string mode = value.get<std::string>();
                if (mode != "legacy_two_bucket" && mode != "classified") {
                    addDiagnostic(result.diagnostics,
                        CookDiagnosticSeverity::Warning,
                        "GLTF_TRANSPARENCY_EXECUTION_UNKNOWN",
                        "/" + key,
                        std::string("Unknown transparency execution mode was normalized to ") +
                            safeMode + ".");
                    continue;
                }
                result.values[key] = mode;
                continue;
            }
            if (key == "transparency_policies") {
                if (!value.is_object()) {
                    addDiagnostic(result.diagnostics,
                        CookDiagnosticSeverity::Warning,
                        "GLTF_TRANSPARENCY_POLICIES_TYPE",
                        "/" + key,
                        "Transparency policies must be an object; an empty policy map was selected.");
                    continue;
                }
                Json normalized = Json::object();
                for (const auto& [guidText, rawPolicy] : value.items()) {
                    const std::string field = "/" + key + "/" + guidText;
                    const std::optional<AssetGuid> guid =
                        AssetGuid::parse(guidText);
                    if (!guid || guid->isNil()) {
                        addDiagnostic(result.diagnostics,
                            CookDiagnosticSeverity::Warning,
                            "GLTF_TRANSPARENCY_TARGET_GUID",
                            field,
                            "Transparency policy target is not a non-nil stable GUID and was ignored.");
                        continue;
                    }
                    TransparencyPolicyV1 policy;
                    const auto policySchema = rawPolicy.is_object()
                        ? rawPolicy.find("schema_version")
                        : rawPolicy.end();
                    const bool currentPolicySchema =
                        rawPolicy.is_object() &&
                        policySchema != rawPolicy.end() &&
                        policySchema->is_number_integer() &&
                        policySchema->get<int64_t>() ==
                            TransparencyPolicyV1::SchemaVersion;
                    if (!currentPolicySchema) {
                        addDiagnostic(result.diagnostics,
                            CookDiagnosticSeverity::Warning,
                            "GLTF_TRANSPARENCY_POLICY_SCHEMA",
                            field,
                            "Unknown transparency policy schema was normalized to Auto defaults.");
                    } else {
                        if (const auto found = rawPolicy.find("class");
                            found != rawPolicy.end()) {
                            if (found->is_string()) {
                                const auto parsed = transparencyClassSetting(
                                    found->get<std::string>());
                                if (parsed) policy.requestedClass = *parsed;
                                else addDiagnostic(result.diagnostics,
                                    CookDiagnosticSeverity::Warning,
                                    "GLTF_TRANSPARENCY_CLASS_UNKNOWN",
                                    field + "/class",
                                    "Unknown transparency class was normalized to Auto.");
                            } else addDiagnostic(result.diagnostics,
                                CookDiagnosticSeverity::Warning,
                                "GLTF_TRANSPARENCY_CLASS_UNKNOWN",
                                field + "/class",
                                "Unknown transparency class was normalized to Auto.");
                        }
                        if (const auto found = rawPolicy.find("quality");
                            found != rawPolicy.end()) {
                            if (found->is_string()) {
                                const auto parsed = transparencyQualitySetting(
                                    found->get<std::string>());
                                if (parsed) policy.quality = *parsed;
                                else addDiagnostic(result.diagnostics,
                                    CookDiagnosticSeverity::Warning,
                                    "GLTF_TRANSPARENCY_QUALITY_UNKNOWN",
                                    field + "/quality",
                                    "Unknown transparency quality was normalized to Ordinary2.");
                            } else addDiagnostic(result.diagnostics,
                                CookDiagnosticSeverity::Warning,
                                "GLTF_TRANSPARENCY_QUALITY_UNKNOWN",
                                field + "/quality",
                                "Unknown transparency quality was normalized to Ordinary2.");
                        }
                        if (const auto found = rawPolicy.find("priority");
                            found != rawPolicy.end()) {
                            if (found->is_number_integer()) {
                                const int64_t priority = found->get<int64_t>();
                                policy.priority = static_cast<int32_t>(
                                    std::clamp(priority,
                                        static_cast<int64_t>(
                                            std::numeric_limits<int32_t>::min()),
                                        static_cast<int64_t>(
                                            std::numeric_limits<int32_t>::max())));
                                if (priority != policy.priority) {
                                    addDiagnostic(result.diagnostics,
                                        CookDiagnosticSeverity::Warning,
                                        "GLTF_TRANSPARENCY_PRIORITY_RANGE",
                                        field + "/priority",
                                        "Transparency priority was clamped to the signed 32-bit range.");
                                }
                            } else {
                                addDiagnostic(result.diagnostics,
                                    CookDiagnosticSeverity::Warning,
                                    "GLTF_TRANSPARENCY_PRIORITY_RANGE",
                                    field + "/priority",
                                    "Invalid transparency priority was normalized to zero.");
                            }
                        }
                        if (const auto found = rawPolicy.find(
                                "thin_sheet_thickness_m");
                            found != rawPolicy.end()) {
                            if (found->is_number()) {
                                const double thickness = found->get<double>();
                                if (std::isfinite(thickness) && thickness >= 0.0 &&
                                    thickness <= 1.0e6) {
                                    policy.thinSheetThicknessMeters =
                                        static_cast<float>(thickness);
                                } else {
                                    addDiagnostic(result.diagnostics,
                                        CookDiagnosticSeverity::Warning,
                                        "GLTF_TRANSPARENCY_THICKNESS_RANGE",
                                        field + "/thin_sheet_thickness_m",
                                        "Invalid thin-sheet thickness was normalized to zero metres.");
                                }
                            } else {
                                addDiagnostic(result.diagnostics,
                                    CookDiagnosticSeverity::Warning,
                                    "GLTF_TRANSPARENCY_THICKNESS_RANGE",
                                    field + "/thin_sheet_thickness_m",
                                    "Invalid thin-sheet thickness was normalized to zero metres.");
                            }
                        }
                        const std::set<std::string> policyFields{
                            "class", "priority", "quality",
                            "schema_version", "thin_sheet_thickness_m",
                        };
                        for (const auto& [policyKey, ignored] :
                            rawPolicy.items()) {
                            (void)ignored;
                            if (!policyFields.contains(policyKey)) {
                                addDiagnostic(result.diagnostics,
                                    CookDiagnosticSeverity::Warning,
                                    "GLTF_TRANSPARENCY_POLICY_FIELD_UNKNOWN",
                                    field + "/" + policyKey,
                                    "Unknown transparency policy field was ignored.");
                            }
                        }
                    }
                    normalized[guid->toString()] = {
                        { "class", transparencyClassSettingName(
                            policy.requestedClass) },
                        { "priority", policy.priority },
                        { "quality", std::string(
                            transparencyQualityName(policy.quality)) },
                        { "schema_version",
                            TransparencyPolicyV1::SchemaVersion },
                        { "thin_sheet_thickness_m",
                            policy.thinSheetThicknessMeters },
                    };
                }
                result.values[key] = std::move(normalized);
                continue;
            }
            if (key == "cluster_builder") continue;
            if (!value.is_boolean()) {
                addError(result.diagnostics, "GLTF_SETTINGS_TYPE",
                    "/" + key, "glTF model setting must be boolean.");
                continue;
            }
            result.values[key] = value;
        }
        // M8.2: a clustered cook depends on the cluster builder, so its
        // revision and default settings are part of the settings the parent's
        // CookKey hashes. Not an authored setting: it is derived here.
        if (result.values.value("generate_clusters", false)) {
            const ModelClusterBuildSettings defaults = clusterBuildSettings(result.values);
            result.values["cluster_builder"] = "abi" +
                std::to_string(ModelClusterBuilderAbiVersion) + "/" +
                std::to_string(defaults.maxTriangles) + "/" +
                std::to_string(defaults.maxVertices) + "/" +
                std::to_string(defaults.hierarchyWidth) + "/" +
                std::to_string(defaults.sloppyFallback) + "/" +
                std::to_string(defaults.sloppyErrorFactor) + "/" +
                std::to_string(defaults.preserveFolds) + "/" +
                std::to_string(defaults.permissive) + "/" +
                std::to_string(defaults.orientToSource) + "/" +
                std::to_string(defaults.updateVertices) + "/" +
                std::to_string(defaults.fallbackTriangleDivisor);
            if (defaults.preserveCoverage != 0u) {
                result.values["cluster_builder"] =
                    result.values["cluster_builder"].get<std::string>() + "/coverage" + std::to_string(defaults.preserveCoverage);
            }
            // M8b.8: double-sided primitives preserve coverage by default.
            if (result.values.value("cluster_thin_coverage", true)) {
                result.values["cluster_builder"] =
                    result.values["cluster_builder"].get<std::string>() + "/thin2";
            }
            // M8b.5: LOD chains cut from the DAG are part of the product.
            if (result.values.value("generate_lods", false) &&
                !result.values.value("cluster_separate_lods", false)) {
                result.values["cluster_builder"] =
                    result.values["cluster_builder"].get<std::string>() + "/cutlods2";
            }
        }
        if (result.values["bake_node_transforms"] != true ||
            result.values["preserve_rt_geometry"] != true) {
            addError(result.diagnostics, "GLTF_SETTINGS_REQUIRED_CONTRACT", "/",
                "M3.4 requires baked node transforms and RT-preserving geometry.");
        }
        if (result.values.value("lod_allow_boundary_collapse", false) &&
            !result.values.value("generate_lods", false)) {
            addError(result.diagnostics, "GLTF_LOD_BOUNDARY_REQUIRES_LODS",
                "/lod_allow_boundary_collapse",
                "Boundary-aware LOD collapse requires generate_lods=true.");
        }
        if (result.values.value("lod_split_boundary_fans", false) &&
            !result.values.value("generate_lods", false)) {
            addError(result.diagnostics, "GLTF_LOD_FAN_SPLIT_REQUIRES_LODS",
                "/lod_split_boundary_fans",
                "Boundary-fan LOD normalization requires generate_lods=true.");
        }
        if (result.values.value("lod_transactional_orientation", false) &&
            !result.values.value("generate_lods", false)) {
            addError(result.diagnostics, "GLTF_LOD_ORIENTATION_REQUIRES_LODS",
                "/lod_transactional_orientation",
                "Transactional LOD orientation requires generate_lods=true.");
        }
        if (result.values.value("lod_transactional_topology", false) &&
            !result.values.value("generate_lods", false)) {
            addError(result.diagnostics, "GLTF_LOD_TOPOLOGY_REQUIRES_LODS",
                "/lod_transactional_topology",
                "Transactional LOD topology requires generate_lods=true.");
        }
        if (hasCookErrors(result.diagnostics)) return result;
        const CanonicalSettingsResult canonical =
            canonicalizeSettings(result.values);
        result.canonicalBytes = canonical.bytes;
        result.diagnostics.insert(result.diagnostics.end(),
            canonical.diagnostics.begin(), canonical.diagnostics.end());
        return result;
    }

    CookProduct GltfModelImporter::cook(
        const ParsedSourceAsset& source,
        const NormalizedImportSettings& settings,
        const CookTarget& target,
        const AssetCookContext& context,
        std::stop_token stopToken) const {
        CookProduct failed{
            .artifactType = "iridium.model",
            .artifactSchemaVersion = kCookedModelSchemaVersion,
        };
        const auto cancelled =
            [&stopToken] {
                if (stopToken.stop_requested()) {
                    throw std::runtime_error(
                        "glTF model cook was cancelled.");
                }
            };
        if (stopToken.stop_requested()) {
            addError(
                failed.diagnostics,
                "GLTF_COOK_CANCELLED", "/",
                "glTF model cook was cancelled.");
            return failed;
        }
        if (hasCookErrors(source.diagnostics) || !settings.valid() ||
            context.assetGuid.isNil()) {
            addError(failed.diagnostics, "GLTF_COOK_INPUT", "/",
                "glTF cook input, settings, or root asset GUID is invalid.");
            return failed;
        }

        try {
            cancelled();
            const GltfParsedDocumentView document =
                decodeGltfParsedDocument(source.documentBytes);
            Json parsed = Json::parse(document.json);
            if (document.schema != kParsedDocumentSchema ||
                parsed.at("schema").get<uint32_t>() !=
                kParsedDocumentSchema) {
                throw std::runtime_error(
                    "Parsed glTF intermediate schema is unsupported.");
            }
            if (settings.values.contains("material_overrides")) {
                if (!parsed.contains("material_source"))
                    throw std::runtime_error("Material authoring requires reparsing the source asset");
                Json& materialSource = parsed.at("material_source");
                std::set<std::string> appliedGuids;
                for (auto& raw : parsed.at("materials")) {
                    const int64_t index = raw.at("source_index").get<int64_t>();
                    if (index < 0) continue;
                    const auto guid = subassetGuid(context, "materials/" + std::to_string(index));
                    if (!guid) continue;
                    const auto found = settings.values.at("material_overrides").find(guid->toString());
                    if (found == settings.values.at("material_overrides").end()) continue;
                    nlohmann::json edited = materialSource.at("materials").at(index);
                    applyMaterialAuthoringPatch(edited, *found);
                    materialSource.at("materials").at(index) = std::move(edited);
                    appliedGuids.insert(guid->toString());
                }
                for (const auto& [guid, patch] : settings.values.at("material_overrides").items()) {
                    (void)patch;
                    if (!appliedGuids.contains(guid))
                        addDiagnostic(failed.diagnostics, CookDiagnosticSeverity::Warning,
                            "GLTF_MATERIAL_OVERRIDE_ORPHAN", "/material_overrides/" + guid,
                            "Material is missing; its saved edits are retained but not reassigned");
                }
                const auto authoredDocument = importGltfSourceMaterialsJson(materialSource.dump());
                if (authoredDocument.hasErrors()) {
                    for (const auto& diagnostic : authoredDocument.diagnostics())
                        addError(failed.diagnostics, diagnostic.code,
                            "/material_overrides" + diagnostic.path, diagnostic.message);
                    return failed;
                }
                const auto effective = compileSourceMaterialDocument(authoredDocument, MaterialCompilePolicy::Strict);
                if (!effective.succeeded()) {
                    // A material's own errors are on that material, not on the
                    // document: report them, or the failed (empty) product would
                    // carry no error and be stored as if the cook had succeeded.
                    for (const auto& diagnostic : effective.diagnostics)
                        if (diagnostic.severity == MaterialCompileSeverity::Error)
                            addError(failed.diagnostics, diagnostic.code, "/material_overrides", diagnostic.message);
                    for (size_t index = 0; index < effective.materials.size(); ++index)
                        for (const auto& diagnostic : effective.materials[index].diagnostics)
                            if (diagnostic.severity == MaterialCompileSeverity::Error)
                                addError(failed.diagnostics, diagnostic.code,
                                    "/material_overrides/materials/" + std::to_string(index),
                                    diagnostic.message);
                    if (!hasCookErrors(failed.diagnostics))
                        addError(failed.diagnostics, "GLTF_MATERIAL_OVERRIDE_INVALID",
                            "/material_overrides", "The edited materials do not compile.");
                    return failed;
                }
                for (auto& raw : parsed.at("materials")) {
                    const int64_t index = raw.at("source_index").get<int64_t>();
                    if (index < 0) continue;
                    const auto& material = *effective.materials.at(index).material;
                    raw["compiled_product"] = hexEncode(serializeCompiledMaterial(material));
                    raw["content_hash"] = material.contentHash;
                    raw["coverage"] = static_cast<uint32_t>(sourceCoverage(material.standard.alphaMode));
                    raw["double_sided"] = material.standard.doubleSided;
                }
            }
            const Json& materials = parsed.at("materials");
            CookedModelProductData data;
            const std::string requestedExecutionMode =
                settings.values.at("transparency_execution_mode")
                    .get<std::string>();
            data.manifest.transparencyExecutionMode =
                requestedExecutionMode == "classified"
                    ? TransparencyExecutionMode::Classified
                    : TransparencyExecutionMode::LegacyTwoBucket;
            TextureImporter textureImporter;
            std::map<std::string, uint32_t>
                textureViewIndices;
            // M9d D3: images whose embedded colour information was already reported.
            std::vector<AssetGuid> colorProfileReported;
            std::vector<EmbeddedTextureViewJob>
                textureViewJobs;

            std::set<int64_t> usedMaterialIndices;
            for (const Json& primitive :
                parsed.at("primitives")) {
                cancelled();
                usedMaterialIndices.insert(
                    primitive.at("material_index")
                        .get<int64_t>());
            }
            uint64_t completedMaterials = 0;
            reportCookProgress(context, "materials", 0, materials.size(),
                "Compiling model materials and texture recipes");
            for (const Json& raw : materials) {
                cancelled();
                ++completedMaterials;
                const int64_t sourceIndex =
                    raw.at("source_index").get<int64_t>();
                if (sourceIndex < 0 &&
                    !usedMaterialIndices.contains(sourceIndex)) {
                    if (progressCheckpoint(completedMaterials,
                            materials.size(), 4)) {
                        reportCookProgress(context, "materials",
                            completedMaterials, materials.size(),
                            "Skipped unused default material");
                    }
                    continue;
                }
                const std::string materialKey = sourceIndex < 0
                    ? "materials/default"
                    : "materials/" +
                        std::to_string(sourceIndex);
                const std::optional<AssetGuid> materialGuid =
                    subassetGuid(context, materialKey);
                if (!materialGuid) {
                    addError(failed.diagnostics,
                        "GLTF_MATERIAL_GUID_MISSING",
                        materialKey,
                        "Persist this material source key in the asset metadata sidecar.");
                    continue;
                }
                const std::vector<std::byte> compiledBytes =
                    hexDecode(raw.at("compiled_product")
                        .get<std::string>());
                const CompiledMaterialReadResult compiled =
                    readCompiledMaterial(compiledBytes);
                if (!compiled.valid()) {
                    addError(failed.diagnostics,
                        "GLTF_COMPILED_MATERIAL_INVALID",
                        materialKey,
                        "Parsed material payload failed canonical closure validation.");
                    continue;
                }

                CompiledMaterial compiledMaterial =
                    *compiled.material;
                if (const auto policy = transparencyPolicyFor(
                        settings, *materialGuid)) {
                    MaterialCompileResult applied =
                        applyCompiledTransparencyPolicy(
                            compiledMaterial, *policy,
                            TransparencyTopology::Unknown);
                    for (const MaterialCompileDiagnostic& diagnostic :
                        applied.diagnostics) {
                        addDiagnostic(failed.diagnostics,
                            diagnostic.severity ==
                                    MaterialCompileSeverity::Error
                                ? CookDiagnosticSeverity::Error
                                : diagnostic.severity ==
                                    MaterialCompileSeverity::Warning
                                    ? CookDiagnosticSeverity::Warning
                                    : CookDiagnosticSeverity::Info,
                            "M6_" + diagnostic.code,
                            "/transparency_policies/" +
                                materialGuid->toString(),
                            diagnostic.message);
                    }
                    if (!applied.succeeded()) {
                        addError(failed.diagnostics,
                            "GLTF_TRANSPARENCY_POLICY_COMPILE",
                            materialKey,
                            "Material transparency policy could not be compiled.");
                        continue;
                    }
                    compiledMaterial = *applied.material;
                }

                // M7.9.2f (C2): specular anti-aliasing. Rewrites the
                // material's roughness factors and adds generated roughness
                // operations before its texture views are planned. Both
                // revisions: version 7 is the current cook without LODs.
                const std::vector<RoughnessVarianceUse> varianceUses =
                    planRoughnessVariance(compiledMaterial,
                        specularAntialiasingStrength(settings, *materialGuid),
                        materialKey, failed.diagnostics);

                CookedModelMaterial material{
                    .materialGuid = *materialGuid,
                    .sourceKey = materialKey,
                    .compiled = std::move(compiledMaterial),
                };
                for (size_t operationIndex = 0;
                    operationIndex <
                        material.compiled.textureOperations.size();
                    ++operationIndex) {
                    cancelled();
                    const CompiledTextureOperation& operation =
                        material.compiled.textureOperations[
                            operationIndex];
                    if (!operation.sourceImageIndex) {
                        addError(failed.diagnostics,
                            "GLTF_TEXTURE_IMAGE_MISSING",
                            materialKey + "/texture_operations/" +
                                std::to_string(operationIndex),
                            "glTF material texture operation has no source image identity.");
                        continue;
                    }
                    const std::string imageKey =
                        "images/" + std::to_string(
                            *operation.sourceImageIndex);
                    const std::optional<AssetGuid> textureGuid =
                        subassetGuid(context, imageKey);
                    if (!textureGuid) {
                        addError(failed.diagnostics,
                            "GLTF_IMAGE_GUID_MISSING",
                            imageKey,
                            "Persist this image source key in the asset metadata sidecar.");
                        continue;
                    }
                    const auto imagePayload =
                        std::ranges::find_if(
                            source.subassetPayloads,
                            [&imageKey](
                                const ParsedSourceAsset::
                                    SubassetPayload& payload) {
                                return payload.sourceKey ==
                                    imageKey;
                            });
                    if (imagePayload ==
                        source.subassetPayloads.end()) {
                        addError(failed.diagnostics,
                            "GLTF_IMAGE_PAYLOAD_MISSING",
                            imageKey,
                            "Parsed image payload is unavailable for texture cooking.");
                        continue;
                    }

                    const TextureSemantic semantic =
                        cookedTextureSemantic(
                            operation.semantic);
                    const bool coverageSemantic =
                        operation.semantic ==
                            SourceTextureSemantic::BaseColor ||
                        operation.semantic ==
                            SourceTextureSemantic::Diffuse;
                    const char* alphaMode = "opaque";
                    if (coverageSemantic &&
                        material.compiled.standard.alphaMode ==
                            SourceAlphaMode::Mask) {
                        alphaMode = "coverage";
                    } else if (coverageSemantic &&
                        material.compiled.standard.alphaMode ==
                            SourceAlphaMode::Blend) {
                        alphaMode = "straight";
                    }
                    Json textureSettings{
                        { "alpha_coverage_threshold",
                            material.compiled.standard.alphaCutoff },
                        { "alpha_mode", alphaMode },
                        { "flip_green", false },
                        { "mip_policy", "full_chain" },
                        { "quality",
                            target.profile ==
                                "editor"
                                ? "iteration"
                                : target.qualityPolicy ==
                                "production"
                                ? "production"
                                : "iteration" },
                        { "reconstruct_normal_z",
                            semantic ==
                                TextureSemantic::Normal },
                        { "semantic",
                            textureSemanticSetting(semantic) },
                        { "view_color_space",
                            operation.transfer ==
                                SourceTextureTransfer::Srgb
                                ? "srgb" : "linear" },
                    };
                    // M9d D3: a per-image colour space (glTF's sRGB by default). Present
                    // in the view's settings only when it changes the cook.
                    if (semantic == TextureSemantic::Color &&
                        operation.transfer == SourceTextureTransfer::Srgb) {
                        const TextureGamutSettings gamut = gltf_import::imageColorGamut(
                            settings.values, *textureGuid, imagePayload->bytes,
                            operation.semantic, imageKey, colorProfileReported,
                            failed.diagnostics);
                        if (!gamut.isDefault())
                            textureSettings["color_gamut"] =
                                gltf_import::textureGamutSettingsJson(gamut);
                    }
                    const auto variance = std::ranges::find_if(varianceUses,
                        [operationIndex](const RoughnessVarianceUse& use) {
                            return use.operationIndex == operationIndex;
                        });
                    const ParsedSourceAsset::SubassetPayload*
                        pairedNormalPayload = nullptr;
                    if (variance != varianceUses.end()) {
                        Json block{
                            { "mode", variance->generated
                                ? "generated_from_normal" : "paired_normal" },
                            { "normal_scale", variance->normalScale },
                            { "roughness_factor", variance->roughnessFactor },
                            { "strength", variance->strength },
                        };
                        if (!variance->generated) {
                            const std::string normalKey = "images/" +
                                std::to_string(variance->normalImageIndex);
                            const auto normalPayload = std::ranges::find_if(
                                source.subassetPayloads,
                                [&normalKey](const ParsedSourceAsset::
                                        SubassetPayload& payload) {
                                    return payload.sourceKey == normalKey;
                                });
                            if (normalPayload == source.subassetPayloads.end() ||
                                normalPayload->bytes.empty()) {
                                addError(failed.diagnostics,
                                    "GLTF_IMAGE_PAYLOAD_MISSING", normalKey,
                                    "The normal image paired with a roughness texture is unavailable.");
                                continue;
                            }
                            block["normal_source_sha256"] =
                                sha256(normalPayload->bytes);
                            pairedNormalPayload = &*normalPayload;
                        }
                        textureSettings["roughness_from_normal"] = std::move(block);
                    }
                    const NormalizedImportSettings normalized =
                        textureImporter.normalizeSettings(
                            1, textureSettings, true);
                    if (!normalized.valid()) {
                        addError(failed.diagnostics,
                            "GLTF_TEXTURE_SETTINGS",
                            imageKey,
                            "Derived texture-view settings are invalid.");
                        continue;
                    }
                    const std::string recipeKey =
                        textureGuid->toString() + ":" +
                        sha256(normalized.canonicalBytes);
                    uint32_t textureViewIndex = 0;
                    if (const auto existing =
                        textureViewIndices.find(recipeKey);
                        existing !=
                            textureViewIndices.end()) {
                        textureViewIndex =
                            existing->second;
                    } else {
                        const std::string derivedCookKey =
                            embeddedTextureCookKey(
                                textureImporter, *textureGuid,
                                *imagePayload, normalized,
                                target);
                        textureViewIndex = static_cast<uint32_t>(
                            data.textureViews.size());
                        data.textureViews.emplace_back();
                        textureViewJobs.push_back({
                            .outputIndex = textureViewIndex,
                            .textureGuid = *textureGuid,
                            .sourceImageIndex =
                                *operation.sourceImageIndex,
                            .imagePayload = &*imagePayload,
                            .pairedNormalPayload = pairedNormalPayload,
                            .settings = normalized,
                            .derivedCookKey = derivedCookKey,
                            .imageKey = imageKey,
                        });
                        textureViewIndices.emplace(
                            recipeKey, textureViewIndex);
                    }
                    material.textureBindings.push_back({
                        .operationIndex =
                            static_cast<uint32_t>(
                                operationIndex),
                        .sourceImageIndex =
                            *operation.sourceImageIndex,
                        .textureViewIndex =
                            textureViewIndex,
                        .textureGuid = *textureGuid,
                    });
                }
                data.materials.push_back(std::move(material));
                if (progressCheckpoint(completedMaterials,
                        materials.size(), 4)) {
                    reportCookProgress(context, "materials",
                        completedMaterials, materials.size(),
                        materialKey);
                }
            }
            // M7.9.1c: a cook that requests child artifacts gets a schema 8
            // parent that references its texture views. The legacy revision
            // keeps its historical self-contained form.
            const bool referenceTextures = context.childArtifacts &&
                revision_ != GltfModelImporterRevision::LegacyLod0V7;
            std::vector<CookChildArtifact> textureChildren;
            cookEmbeddedTextureViews(data, textureViewJobs,
                target, context, stopToken, referenceTextures,
                textureChildren, failed.diagnostics);
            if (hasCookErrors(failed.diagnostics)) return failed;

            const Json& primitives = parsed.at("primitives");
            uint64_t completedPrimitives = 0;
            reportCookProgress(context, "geometry", 0,
                primitives.size(),
                "Converting model geometry");
            for (const Json& raw : primitives) {
                cancelled();
                const uint32_t sourceNode = raw.at("source_node").get<uint32_t>();
                const uint32_t sourceMesh = raw.at("source_mesh").get<uint32_t>();
                const uint32_t sourcePrimitive =
                    raw.at("source_primitive").get<uint32_t>();
                const std::string primitiveKey =
                    "nodes/" + std::to_string(sourceNode) + "/meshes/" +
                    std::to_string(sourceMesh) + "/primitives/" +
                    std::to_string(sourcePrimitive);
                const std::optional<AssetGuid> primitiveGuid =
                    subassetGuid(context, primitiveKey);
                if (!primitiveGuid) {
                    addError(failed.diagnostics,
                        "GLTF_PRIMITIVE_GUID_MISSING", primitiveKey,
                        "Persist this primitive source key in the asset metadata sidecar.");
                    continue;
                }

                const int64_t materialIndex =
                    raw.at("material_index").get<int64_t>();
                const std::string materialKey = materialIndex < 0
                    ? "materials/default"
                    : "materials/" + std::to_string(materialIndex);
                const std::optional<AssetGuid> materialGuid =
                    subassetGuid(context, materialKey);
                if (!materialGuid) {
                    addError(failed.diagnostics,
                        "GLTF_MATERIAL_GUID_MISSING", materialKey,
                        "Persist this material source key in the asset metadata sidecar.");
                    continue;
                }
                const Json* material = nullptr;
                for (const Json& candidate : materials) {
                    cancelled();
                    if (candidate.at("source_index").get<int64_t>() ==
                        materialIndex) {
                        material = &candidate;
                        break;
                    }
                }
                if (!material) {
                    throw std::runtime_error(
                        "Parsed primitive material record is missing.");
                }
                const ModelCoverage coverage = coverageFromInteger(
                    material->at("coverage").get<uint32_t>());
                const bool doubleSided =
                    material->at("double_sided").get<bool>();
                const auto cookedMaterial = std::ranges::find_if(
                    data.materials,
                    [&materialGuid](
                        const CookedModelMaterial& candidate) {
                        return candidate.materialGuid ==
                            *materialGuid;
                    });
                if (cookedMaterial == data.materials.end()) {
                    throw std::runtime_error(
                        "Parsed primitive compiled material is missing.");
                }
                CompiledTransparencyPolicy primitiveTransparency =
                    cookedMaterial->compiled.transparency;
                TransparencyPolicyV1 effectiveTransparencyPolicy{
                    .requestedClass = primitiveTransparency.requestedClass,
                    .quality = primitiveTransparency.quality,
                    .priority = primitiveTransparency.priority,
                    .thinSheetThicknessMeters =
                        primitiveTransparency.thinSheetThicknessMeters,
                };
                if (const auto policy = transparencyPolicyFor(
                        settings, *primitiveGuid)) {
                    effectiveTransparencyPolicy = *policy;
                    const MaterialCompileResult applied =
                        applyCompiledTransparencyPolicy(
                            cookedMaterial->compiled, *policy,
                            TransparencyTopology::Unknown);
                    for (const MaterialCompileDiagnostic& diagnostic :
                        applied.diagnostics) {
                        addDiagnostic(failed.diagnostics,
                            diagnostic.severity ==
                                    MaterialCompileSeverity::Error
                                ? CookDiagnosticSeverity::Error
                                : diagnostic.severity ==
                                    MaterialCompileSeverity::Warning
                                    ? CookDiagnosticSeverity::Warning
                                    : CookDiagnosticSeverity::Info,
                            "M6_" + diagnostic.code,
                            "/transparency_policies/" +
                                primitiveGuid->toString(),
                            diagnostic.message);
                    }
                    if (!applied.succeeded()) {
                        addError(failed.diagnostics,
                            "GLTF_TRANSPARENCY_PRIMITIVE_POLICY_COMPILE",
                            primitiveKey,
                            "Primitive transparency policy could not be compiled.");
                        continue;
                    }
                    primitiveTransparency =
                        applied.material->transparency;
                }

                const Json& transformValues = raw.at("transform");
                if (!transformValues.is_array() ||
                    transformValues.size() != 16) {
                    throw std::runtime_error(
                        "Parsed primitive transform is invalid.");
                }
                glm::mat4 transform(1.0f);
                size_t transformIndex = 0;
                for (uint32_t column = 0; column < 4; ++column) {
                    for (uint32_t row = 0; row < 4; ++row) {
                        transform[column][row] =
                            transformValues[transformIndex++].get<float>();
                    }
                }
                const float importScale =
                    settings.values.at(
                        "import_scale").get<float>();
                transform = glm::scale(
                    glm::mat4(1.0f),
                    glm::vec3(importScale)) *
                    transform;
                const glm::mat3 linear(transform);
                const float determinant = glm::determinant(linear);
                if (!std::isfinite(determinant) ||
                    std::abs(determinant) <= 1.0e-12f) {
                    throw std::runtime_error(
                        "Primitive node transform is singular or non-finite.");
                }
                const bool mirrored = determinant < 0.0f;
                const glm::mat3 normalTransform =
                    glm::transpose(glm::inverse(linear));

                const Json& geometryValues = raw.at("geometry");
                if (!geometryValues.is_array() || geometryValues.size() != 4) {
                    throw std::runtime_error(
                        "Parsed primitive geometry range is invalid.");
                }
                const GltfGeometryRange geometryRange{
                    geometryValues[0].get<uint64_t>(), geometryValues[1].get<uint64_t>(),
                    geometryValues[2].get<uint64_t>(), geometryValues[3].get<uint64_t>(),
                };
                std::vector<WorkingVertex> vertices;
                readGltfVertices(document.geometry, geometryRange, vertices);
                std::vector<uint32_t> sourceIndices;
                readGltfIndices(document.geometry, geometryRange, sourceIndices);
                cancelled();
                const auto sourceTopology = static_cast<fastgltf::PrimitiveType>(
                    raw.at("topology").get<uint32_t>());
                std::vector<uint32_t> localIndices =
                    canonicalTriangleIndices(sourceTopology, sourceIndices);
                const bool reverseWinding =
                    settings.values.at("reverse_winding").get<bool>();
                std::vector<uint32_t> repairIndices = localIndices;
                if (reverseWinding) {
                    for (size_t triangle = 0;
                        triangle + 2 < repairIndices.size();
                        triangle += 3) {
                        std::swap(repairIndices[triangle + 1],
                            repairIndices[triangle + 2]);
                    }
                    addDiagnostic(
                        failed.diagnostics,
                        CookDiagnosticSeverity::Warning,
                        "GLTF_WINDING_REVERSED",
                        primitiveKey,
                        "The source triangle winding was reversed by import settings.");
                }
                for (uint32_t index : localIndices) {
                    if ((data.indices.size() &
                            0xfffu) == 0) {
                        cancelled();
                    }
                    if (index >= vertices.size()) {
                        throw std::runtime_error(
                            "Canonical primitive index exceeds vertex count.");
                    }
                }

                uint32_t attributeMask =
                    raw.at("attribute_mask").get<uint32_t>();
                uint32_t primitiveFlags =
                    doubleSided ? ModelPrimitiveDoubleSided : 0;
                if (mirrored) {
                    primitiveFlags |= ModelPrimitiveMirroredTransform;
                }
                const bool missingNormals =
                    (attributeMask &
                        ModelAttributeNormal) == 0;
                const bool invalidNormals =
                    std::ranges::any_of(
                        vertices,
                        [](const WorkingVertex&
                            vertex) {
                            return !usableDirection(
                                vertex.normal);
                        });
                const bool recalculateNormals =
                    settings.values.at("recalculate_normals").get<bool>();
                if (missingNormals || invalidNormals ||
                    recalculateNormals) {
                    repairPrimitiveNormals(
                        std::span(vertices),
                        std::span<const uint32_t>(
                            repairIndices),
                        missingNormals || recalculateNormals);
                    attributeMask |=
                        ModelAttributeNormal;
                    addDiagnostic(
                        failed.diagnostics,
                        CookDiagnosticSeverity::Warning,
                        "GLTF_NORMAL_REGENERATED",
                        primitiveKey,
                        "Missing or degenerate vertex normals were regenerated deterministically.");
                }

                bool regenerateTangents =
                    settings.values.at(
                        "recalculate_tangents").get<bool>() ||
                    (attributeMask & ModelAttributeTangent) == 0;
                if (!regenerateTangents) {
                    regenerateTangents =
                        std::ranges::any_of(
                            vertices,
                            [&](const WorkingVertex&
                                vertex) {
                                const glm::vec3
                                    transformedNormal =
                                        normalTransform *
                                        vertex.normal;
                                if (!usableDirection(
                                        transformedNormal)) {
                                    return true;
                                }
                                const glm::vec3 normal =
                                    glm::normalize(
                                        transformedNormal);
                                glm::vec3 tangent =
                                    linear *
                                    glm::vec3(
                                        vertex.tangent);
                                tangent -= normal *
                                    glm::dot(
                                        normal,
                                        tangent);
                                return !usableDirection(
                                    tangent);
                            });
                }
                if (regenerateTangents) {
                    if (settings.values.at("generate_missing_tangents") !=
                        true) {
                        throw std::runtime_error(
                            "Primitive has no usable tangent and generation is disabled.");
                    }
                    generateMikkCompatibleTangents(
                        std::span(vertices), std::span<const uint32_t>(
                            repairIndices));
                    attributeMask |= ModelAttributeTangent;
                    primitiveFlags |= ModelPrimitiveGeneratedTangent;
                    addDiagnostic(
                        failed.diagnostics,
                        CookDiagnosticSeverity::Warning,
                        "GLTF_TANGENT_REGENERATED",
                        primitiveKey,
                        "Missing or degenerate vertex tangents were regenerated deterministically.");
                }

                for (WorkingVertex& vertex : vertices) {
                    if ((static_cast<size_t>(
                            &vertex -
                            vertices.data()) &
                            0xfffu) == 0) {
                        cancelled();
                    }
                    const glm::vec4 position =
                        transform * glm::vec4(vertex.pos, 1.0f);
                    vertex.pos = glm::vec3(position);
                    vertex.normal =
                        glm::normalize(normalTransform * vertex.normal);
                    glm::vec3 tangent = linear * glm::vec3(vertex.tangent);
                    tangent -= vertex.normal *
                        glm::dot(vertex.normal, tangent);
                    if (!std::isfinite(glm::dot(tangent, tangent)) ||
                        glm::dot(tangent, tangent) <= 1.0e-12f) {
                        throw std::runtime_error(
                            "Primitive tangent became degenerate after transform.");
                    }
                    tangent = glm::normalize(tangent);
                    vertex.tangent = glm::vec4(tangent,
                        vertex.tangent.w * (mirrored ? -1.0f : 1.0f));
                    if (!finite(vertex)) {
                        throw std::runtime_error(
                            "Cooked primitive contains non-finite vertex data.");
                    }
                }
                std::vector<glm::vec3> topologyPositions;
                topologyPositions.reserve(vertices.size());
                for (const WorkingVertex& vertex : vertices)
                    topologyPositions.push_back(vertex.pos);
                // Vulkan production pipelines use one clockwise front-face
                // convention. glTF defines counter-clockwise source faces; baked
                // mirrored transforms and the explicit repair override may change
                // that effective orientation. Reverse only the stored index order
                // needed to preserve the chosen semantic front face under the
                // engine's canonical pipeline convention.
                std::vector<uint32_t> runtimeIndices = localIndices;
                const bool reverseForCanonicalWinding =
                    (!mirrored) != reverseWinding;
                if (reverseForCanonicalWinding) {
                    for (size_t triangle = 0;
                        triangle + 2 < runtimeIndices.size();
                        triangle += 3) {
                        std::swap(runtimeIndices[triangle + 1],
                            runtimeIndices[triangle + 2]);
                    }
                }
                std::vector<TriangleConnectedComponent> components;
                const bool splitTransparent = transparentConnectedWork(
                    coverage, primitiveTransparency.resolvedClass);
                if (splitTransparent) {
                    components = findTriangleConnectedComponents(runtimeIndices);
                }
                else {
                    TriangleConnectedComponent component;
                    component.sourceTriangleIndices.resize(
                        runtimeIndices.size() / 3);
                    std::iota(component.sourceTriangleIndices.begin(),
                        component.sourceTriangleIndices.end(), 0u);
                    components.push_back(std::move(component));
                }
                if (splitTransparent && components.size() > 1) {
                    addDiagnostic(failed.diagnostics,
                        CookDiagnosticSeverity::Info,
                        "GLTF_TRANSPARENT_COMPONENT_SPLIT", primitiveKey,
                        "Disconnected transparent triangles were split into stable work items.");
                }

                for (const TriangleConnectedComponent& component : components) {
                    cancelled();
                    const std::string connectedKey = splitTransparent
                        ? primitiveKey + "/components/" +
                            std::to_string(component.sourceTriangleSeed)
                        : primitiveKey;
                    const bool volumeMaterial =
                        (cookedMaterial->compiled.featureFlags &
                            MaterialFeatureVolume) != 0;
                    const bool layeredCandidate = volumeMaterial &&
                        (effectiveTransparencyPolicy.requestedClass ==
                                TransparencyClass::Auto ||
                            effectiveTransparencyPolicy.requestedClass ==
                                TransparencyClass::LayeredGlass);
                    ClosedTriangleTopologyAnalysis topologyAnalysis;
                    TransparencyTopology topology =
                        TransparencyTopology::Unknown;
                    if (layeredCandidate) {
                        topologyAnalysis = analyzeClosedTriangleTopology(
                            topologyPositions, runtimeIndices,
                            component.sourceTriangleIndices);
                        topology = topologyAnalysis.validClosed()
                            ? TransparencyTopology::ValidClosed
                            : TransparencyTopology::Invalid;
                    }
                    else if (effectiveTransparencyPolicy.requestedClass ==
                            TransparencyClass::LayeredGlass) {
                        topology = TransparencyTopology::Invalid;
                    }
                    const MaterialCompileResult topologyApplied =
                        applyCompiledTransparencyPolicy(
                            cookedMaterial->compiled,
                            effectiveTransparencyPolicy, topology);
                    for (const MaterialCompileDiagnostic& diagnostic :
                            topologyApplied.diagnostics) {
                        addDiagnostic(failed.diagnostics,
                            diagnostic.severity ==
                                    MaterialCompileSeverity::Error
                                ? CookDiagnosticSeverity::Error
                                : diagnostic.severity ==
                                    MaterialCompileSeverity::Warning
                                    ? CookDiagnosticSeverity::Warning
                                    : CookDiagnosticSeverity::Info,
                            "M6_" + diagnostic.code, connectedKey,
                            diagnostic.message);
                    }
                    if (!topologyApplied.succeeded()) {
                        addError(failed.diagnostics,
                            "GLTF_TRANSPARENCY_TOPOLOGY_POLICY_COMPILE",
                            connectedKey,
                            "Connected primitive transparency policy could not be resolved after topology validation.");
                        continue;
                    }
                    const CompiledTransparencyPolicy componentTransparency =
                        topologyApplied.material->transparency;
                    if (layeredCandidate) {
                        if (topologyAnalysis.validClosed()) {
                            addDiagnostic(failed.diagnostics,
                                CookDiagnosticSeverity::Info,
                                "GLTF_TRANSPARENCY_CLOSED_TOPOLOGY",
                                connectedKey,
                                "Connected primitive is a consistently oriented closed manifold and resolved to LayeredGlass.");
                        }
                        else {
                            addDiagnostic(failed.diagnostics,
                                CookDiagnosticSeverity::Warning,
                                "GLTF_TRANSPARENCY_LAYERED_TOPOLOGY_INVALID",
                                connectedKey,
                                "LayeredGlass topology proof failed (boundary=" +
                                    std::to_string(topologyAnalysis.boundaryEdgeCount) +
                                    ", nonmanifold=" +
                                    std::to_string(topologyAnalysis.nonManifoldEdgeCount) +
                                    ", orientation=" +
                                    std::to_string(topologyAnalysis.inconsistentOrientationEdgeCount) +
                                    ", degenerate=" +
                                    std::to_string(topologyAnalysis.degenerateTriangleCount) +
                                    "); ThinGlass remains the safe execution class.");
                        }
                    }
                    const uint64_t firstVertex = data.vertices.size();
                    const uint64_t firstIndex = data.indices.size();
                    const uint64_t rtFirstPosition = data.rtPositions.size();
                    const uint64_t rtFirstIndex = data.rtIndices.size();
                    std::vector<uint32_t> remap(vertices.size(),
                        std::numeric_limits<uint32_t>::max());
                    glm::vec3 boundsMin(std::numeric_limits<float>::max());
                    glm::vec3 boundsMax(std::numeric_limits<float>::lowest());

                    uint64_t redundantTriangles = 0;
                    uint64_t cacheMissesSaved = 0;
                    std::vector<uint32_t> cookedTriangles;
                    if (coverage == ModelCoverage::Transparent) {
                        cookedTriangles.assign(
                            component.sourceTriangleIndices.begin(),
                            component.sourceTriangleIndices.end());
                    }
                    else {
                        cookedTriangles = optimizeOpaqueTriangleOrder(
                            runtimeIndices,
                            component.sourceTriangleIndices,
                            vertices.size(), redundantTriangles,
                            cacheMissesSaved);
                    }
                    if (redundantTriangles != 0) {
                        addDiagnostic(failed.diagnostics,
                            CookDiagnosticSeverity::Info,
                            "GLTF_REDUNDANT_TRIANGLES_FILTERED", connectedKey,
                            "Removed " + std::to_string(redundantTriangles) +
                            " exact same-winding opaque triangle duplicates.");
                    }
                    if (cacheMissesSaved != 0) {
                        addDiagnostic(failed.diagnostics,
                            CookDiagnosticSeverity::Info,
                            "GLTF_VERTEX_CACHE_REORDERED", connectedKey,
                            "Deterministic 32-entry cache simulation saved " +
                            std::to_string(cacheMissesSaved) +
                            " vertex fetches; transparent order is preserved.");
                    }

                    std::vector<bool> referenced(vertices.size(), false);
                    for (uint32_t sourceTriangle :
                            cookedTriangles) {
                        for (uint32_t corner = 0; corner < 3; ++corner)
                            referenced[runtimeIndices[
                                sourceTriangle * 3 + corner]] = true;
                    }
                    for (uint32_t sourceIndex = 0;
                        sourceIndex < referenced.size(); ++sourceIndex) {
                        if (!referenced[sourceIndex]) continue;
                        if (data.vertices.size() - firstVertex >=
                            std::numeric_limits<uint32_t>::max()) {
                            throw std::runtime_error(
                                "Connected primitive exceeds 32-bit vertex limits.");
                        }
                        remap[sourceIndex] = static_cast<uint32_t>(
                            data.vertices.size() - firstVertex);
                        const WorkingVertex& vertex = vertices[sourceIndex];
                        boundsMin = glm::min(boundsMin, vertex.pos);
                        boundsMax = glm::max(boundsMax, vertex.pos);
                        data.vertices.push_back({
                            .position = { vertex.pos.x, vertex.pos.y,
                                vertex.pos.z },
                            .color = { vertex.color.x, vertex.color.y,
                                vertex.color.z, vertex.color.w },
                            .normal = { vertex.normal.x, vertex.normal.y,
                                vertex.normal.z },
                            .texCoord0 = { vertex.uv0.x, vertex.uv0.y },
                            .tangent = { vertex.tangent.x,
                                vertex.tangent.y, vertex.tangent.z,
                                vertex.tangent.w },
                            .texCoord1 = { vertex.uv1.x, vertex.uv1.y },
                        });
                        data.rtPositions.push_back({ vertex.pos.x,
                            vertex.pos.y, vertex.pos.z });
                    }
                    for (uint32_t sourceTriangle :
                            cookedTriangles) {
                        for (uint32_t corner = 0; corner < 3; ++corner) {
                            const uint32_t sourceIndex =
                                runtimeIndices[sourceTriangle * 3 + corner];
                            const uint32_t localIndex = remap[sourceIndex];
                            if (firstVertex + localIndex >
                                std::numeric_limits<uint32_t>::max()) {
                                throw std::runtime_error(
                                    "Cooked model exceeds 32-bit production index limits.");
                            }
                            data.indices.push_back(static_cast<uint32_t>(
                                firstVertex + localIndex));
                            data.rtIndices.push_back(localIndex);
                        }
                    }

                    const glm::vec3 center =
                        (boundsMin + boundsMax) * 0.5f;
                    const float radius = glm::length(boundsMax - center);
                    const AssetGuid connectedGuid = splitTransparent
                        ? connectedPrimitiveGuid(*primitiveGuid,
                            component.sourceTriangleSeed)
                        : *primitiveGuid;
                    data.manifest.primitives.push_back({
                        .sourcePrimitiveGuid = *primitiveGuid,
                        .primitiveGuid = connectedGuid,
                        .materialGuid = *materialGuid,
                        .sourceKey = connectedKey,
                        .sourceNode = sourceNode,
                        .sourceMesh = sourceMesh,
                        .sourcePrimitive = sourcePrimitive,
                        .attributeMask = attributeMask,
                        .firstVertex = firstVertex,
                        .vertexCount = data.vertices.size() - firstVertex,
                        .firstIndex = firstIndex,
                        .indexCount = data.indices.size() - firstIndex,
                        .rtFirstPosition = rtFirstPosition,
                        .rtPositionCount = data.rtPositions.size() -
                            rtFirstPosition,
                        .rtFirstIndex = rtFirstIndex,
                        .rtIndexCount = data.rtIndices.size() - rtFirstIndex,
                        .topology = ModelPrimitiveTopology::Triangles,
                        .winding = ModelWinding::Clockwise,
                        .coverage = coverage,
                        .indexFormat = data.vertices.size() - firstVertex <=
                                static_cast<uint64_t>(
                                    std::numeric_limits<uint16_t>::max()) + 1u
                            ? ModelIndexFormat::UInt16
                            : ModelIndexFormat::UInt32,
                        .flags = primitiveFlags,
                        .rtFlags = ModelRtBuildInput |
                            (coverage == ModelCoverage::Opaque
                                ? ModelRtOpaque : ModelRtAllowAnyHit),
                        .transparency = componentTransparency,
                        .bounds = {
                            .aabbMin = { boundsMin.x, boundsMin.y,
                                boundsMin.z },
                            .aabbMax = { boundsMax.x, boundsMax.y,
                                boundsMax.z },
                            .sphereCenter = { center.x, center.y, center.z },
                            .sphereRadius = radius,
                        },
                    });
                }
                ++completedPrimitives;
                if (progressCheckpoint(completedPrimitives,
                        primitives.size(), 10)) {
                    reportCookProgress(context, "geometry",
                        completedPrimitives, primitives.size(),
                        primitiveKey);
                }
            }
            if (hasCookErrors(failed.diagnostics)) return failed;
            data.manifest.vertexCount = data.vertices.size();
            data.manifest.indexCount = data.indices.size();
            data.manifest.rtPositionCount = data.rtPositions.size();
            data.manifest.rtIndexCount = data.rtIndices.size();
            // M8.2: primitives that get a cluster DAG (opaque or alpha-masked
            // triangles). M8b.3 (ADR-0021): a cluster vertex stores colour as
            // eight bits a channel in [0,1]; a primitive with vertex colours
            // outside that range stays on the indexed path.
            const bool generateClusters = settings.values.value("generate_clusters", false) &&
                referenceTextures;
            std::vector<uint32_t> clusterEligible;
            uint64_t colourExcluded = 0;
            if (generateClusters) {
                const auto colourFits = [&](const CookedModelPrimitive& primitive) {
                    for (uint64_t item = 0; item < primitive.vertexCount; ++item) {
                        for (const float channel : data.vertices[static_cast<size_t>(
                                primitive.firstVertex + item)].color) {
                            if (!(channel >= 0.0f && channel <= 1.0f)) return false;
                        }
                    }
                    return true;
                };
                for (uint32_t index = 0; index < data.manifest.primitives.size(); ++index) {
                    const CookedModelPrimitive& primitive = data.manifest.primitives[index];
                    if (primitive.topology == ModelPrimitiveTopology::Triangles &&
                        (primitive.coverage == ModelCoverage::Opaque ||
                            primitive.coverage == ModelCoverage::Masked) &&
                        primitive.indexCount != 0) {
                        if (colourFits(primitive)) clusterEligible.push_back(index);
                        else ++colourExcluded;
                    }
                }
            }
            // M8b.5: with LODs on, an opaque clustered primitive's chain is
            // cut from its DAG below, not generated separately.
            const bool clusterCutLods = generateClusters &&
                settings.values.value("generate_lods", false) &&
                !settings.values.value("cluster_separate_lods", false);
            std::vector<uint8_t> lodFromClusters;
            if (clusterCutLods) {
                lodFromClusters.assign(data.manifest.primitives.size(), 0u);
                for (const uint32_t index : clusterEligible) {
                    if (data.manifest.primitives[index].coverage == ModelCoverage::Opaque)
                        lodFromClusters[index] = 1u;
                }
            }
            if (settings.values.value("generate_lods", false)) {
                if (revision_ == GltfModelImporterRevision::LegacyLod0V7)
                    throw std::invalid_argument("LOD generation requires importer version 8.");
                reportCookProgress(context, "geometry-lods", 0, 1,
                    "Generating bounded-error opaque LOD candidates");
                ModelLodGenerationSettings lodSettings{};
                lodSettings.allowBoundaryEdgeCollapse = settings.values.value(
                    "lod_allow_boundary_collapse", false);
                lodSettings.splitNonManifoldBoundaryFans = settings.values.value(
                    "lod_split_boundary_fans", false);
                lodSettings.preventOrientationChangingMerges =
                    settings.values.value("lod_transactional_orientation", false);
                lodSettings.preventTopologyChangingMerges =
                    settings.values.value("lod_transactional_topology", false);
                ModelLodGenerationStatistics lodStatistics;
                // M7.9.1b: per-primitive LOD results are memoized in the DDC;
                // the product bytes are identical with or without the cache.
                std::optional<DerivedDataModelLodCache> lodCache;
                if (context.derivedDataCache)
                    lodCache.emplace(*context.derivedDataCache, target);
                const size_t generatedChains = appendGeneratedModelLods(
                    data, lodSettings, stopToken, &lodStatistics,
                    lodCache ? &*lodCache : nullptr,
                    [&context](size_t completed, size_t total) {
                        reportCookProgress(context, "geometry-lods",
                            completed, total,
                            "LOD candidates for " + std::to_string(completed) +
                                " of " + std::to_string(total) + " primitives");
                    }, lodFromClusters);
                addDiagnostic(failed.diagnostics, CookDiagnosticSeverity::Info,
                    "GLTF_LOD_CHAINS_GENERATED", "/lod_chains",
                    "Generated " + std::to_string(generatedChains) +
                    " deterministic bounded-error opaque LOD chains using " +
                    (lodSettings.allowBoundaryEdgeCollapse
                        ? "bounded boundary-edge collapse"
                        : "locked boundaries") +
                    (lodSettings.splitNonManifoldBoundaryFans
                        ? " plus split boundary fans"
                        : "") +
                    (lodSettings.preventOrientationChangingMerges
                        ? " plus transactional orientation"
                        : "") +
                    (lodSettings.preventTopologyChangingMerges
                        ? " plus transactional topology"
                        : "") +
                    "; attempted " +
                    std::to_string(lodStatistics.attemptedPrimitiveCount) +
                    " opaque triangle primitives / " +
                    std::to_string(lodStatistics.attemptedTriangleCount) +
                    " triangles, with " +
                    std::to_string(lodStatistics.belowMinimumPrimitiveCount) +
                    " below-minimum, " +
                    std::to_string(lodStatistics.degenerateSourcePrimitiveCount) +
                    " degenerate-source, " +
                    std::to_string(lodStatistics.invalidSourceTopologyPrimitiveCount) +
                    " invalid-topology, and " +
                    std::to_string(lodStatistics.noAcceptedLevelPrimitiveCount) +
                    " proof-rejected primitives; canonical LOD0 and RT geometry "
                    "remain unchanged.");
                addDiagnostic(failed.diagnostics, CookDiagnosticSeverity::Info,
                    "GLTF_LOD_GENERATION_GATES", "/lod_chains",
                    "LOD gate telemetry: " +
                    std::to_string(lodStatistics.edgeConsiderationCount) +
                    " edge considerations, " +
                    std::to_string(lodStatistics.acceptedMergeCount) +
                    " accepted merges, " +
                    std::to_string(lodStatistics.orientationRejectedEdgeCount) +
                    " orientation-rejected merges, " +
                    std::to_string(lodStatistics.correspondenceRejectedEdgeCount) +
                    " correspondence-rejected merges, " +
                    std::to_string(lodStatistics.topologyRejectedEdgeCount) +
                    " topology-rejected merges, " +
                    std::to_string(lodStatistics.boundaryRejectedEdgeCount) +
                    " boundary rejections, " +
                    std::to_string(lodStatistics.attributeRejectedEdgeCount) +
                    " attribute rejections, " +
                    std::to_string(lodStatistics.budgetRejectedEdgeCount) +
                    " budget rejections; level gates rejected " +
                    std::to_string(lodStatistics.orientationRejectedLevelCount) +
                    " orientation, " +
                    std::to_string(lodStatistics.noReductionLevelCount) +
                    " no-reduction, " +
                    std::to_string(lodStatistics.belowMinimumReductionLevelCount) +
                    " below-10%-reduction, " +
                    std::to_string(lodStatistics.correspondenceRejectedLevelCount) +
                    " correspondence, and " +
                    std::to_string(lodStatistics.topologyRejectedLevelCount) +
                    " topology candidates; " +
                    std::to_string(lodStatistics.generatedLevelCount) +
                    " levels accepted.");
                reportCookProgress(context, "geometry-lods", 1, 1,
                    lodCache
                        ? "Opaque LOD candidates complete (" +
                            std::to_string(lodCache->hits()) + " reused, " +
                            std::to_string(lodCache->misses()) + " generated)"
                        : std::string("Opaque LOD candidate generation complete"));
            }
            // M8.2: opt-in cluster DAGs, one child artifact per opaque or
            // alpha-masked triangle primitive. Absent or false leaves the
            // product and its cook key exactly as before.
            std::vector<CookChildArtifact> clusterChildren;
            if (settings.values.value("generate_clusters", false)) {
                if (!referenceTextures) {
                    addDiagnostic(failed.diagnostics, CookDiagnosticSeverity::Warning,
                        "GLTF_CLUSTERS_NEED_CHILD_ARTIFACTS", "/generate_clusters",
                        "Cluster DAGs are child artifacts; this cook does not emit "
                        "children, so none were generated.");
                } else {
                    const std::vector<uint32_t>& eligible = clusterEligible;
                    if (colourExcluded != 0) {
                        addDiagnostic(failed.diagnostics, CookDiagnosticSeverity::Warning,
                            "GLTF_CLUSTERS_VERTEX_COLOUR_RANGE", "/generate_clusters",
                            std::to_string(colourExcluded) + " primitives have vertex colours "
                            "outside [0,1] and keep the indexed path.");
                    }
                    reportCookProgress(context, "geometry-clusters", 0, eligible.size(),
                        "Building cluster hierarchies");
                    uint64_t reused = 0;
                    uint64_t clusterCount = 0;
                    uint64_t cutChains = 0;
                    std::vector<uint32_t> localIndices;
                    std::vector<ModelClusterCutLevel> cutLevels;
                    std::vector<GeneratedModelLod> chainLevels;
                    for (size_t item = 0; item < eligible.size(); ++item) {
                        cancelled();
                        CookedModelPrimitive& primitive =
                            data.manifest.primitives[eligible[item]];
                        const bool cutsWanted = clusterCutLods &&
                            lodFromClusters[eligible[item]] != 0u;
                        cutLevels.clear();
                        localIndices.resize(static_cast<size_t>(primitive.indexCount));
                        for (size_t corner = 0; corner < localIndices.size(); ++corner) {
                            localIndices[corner] = static_cast<uint32_t>(
                                data.indices[static_cast<size_t>(primitive.firstIndex) + corner] -
                                primitive.firstVertex);
                        }
                        ModelClusterChildResult built = buildModelClusterChild(
                            context.derivedDataCache, target, primitive.primitiveGuid,
                            std::span<const CookedModelVertex>(data.vertices).subspan(
                                static_cast<size_t>(primitive.firstVertex),
                                static_cast<size_t>(primitive.vertexCount)),
                            localIndices, clusterBuildSettings(settings.values,
                                (primitive.flags & ModelPrimitiveDoubleSided) != 0u), stopToken,
                            cutsWanted ? &cutLevels : nullptr);
                        cancelled();
                        if (built.reference.cookKey.empty()) {
                            throw std::runtime_error("Cluster build produced no clusters.");
                        }
                        built.reference.primitiveIndex = eligible[item];
                        primitive.meshletSection =
                            static_cast<uint32_t>(data.clusterReferences.size());
                        clusterCount += built.reference.clusterCount;
                        reused += built.cacheHit ? 1u : 0u;
                        data.clusterReferences.push_back(std::move(built.reference));
                        clusterChildren.push_back(std::move(built.child));
                        if (!cutLevels.empty()) {
                            // Appending moves the primitive table: `primitive`
                            // is not used past this point.
                            chainLevels.clear();
                            for (ModelClusterCutLevel& level : cutLevels) {
                                chainLevels.push_back({ std::move(level.vertices),
                                    std::move(level.indices), level.error });
                            }
                            appendModelLodChain(data, eligible[item], chainLevels, stopToken);
                            ++cutChains;
                        }
                        reportCookProgress(context, "geometry-clusters", item + 1,
                            eligible.size(), "Cluster hierarchies for " +
                                std::to_string(item + 1) + " of " +
                                std::to_string(eligible.size()) + " primitives");
                    }
                    addDiagnostic(failed.diagnostics, CookDiagnosticSeverity::Info,
                        "GLTF_CLUSTERS_GENERATED", "/cluster_references",
                        "Built cluster hierarchies for " + std::to_string(eligible.size()) +
                        " primitives (" + std::to_string(clusterCount) + " clusters, " +
                        std::to_string(reused) + " reused from the cache)." +
                        (clusterCutLods ? " Cut " + std::to_string(cutChains) +
                            " indexed LOD chains from them." : std::string()));
                }
            }
            const bool clustered = !data.clusterReferences.empty();
            reportCookProgress(context, "model-product", 0, 1,
                "Serializing model sections");
            std::vector<CookedModelTextureChild> textureReferences;
            if (referenceTextures) {
                textureReferences.reserve(textureChildren.size());
                for (const CookChildArtifact& child : textureChildren) {
                    textureReferences.push_back({
                        .cookKey = child.cookKey,
                        .artifactHash = child.artifactHash,
                    });
                }
            }
            CookProduct product =
                makeCookedModelProduct(data,
                    revision_ == GltfModelImporterRevision::LegacyLod0V7
                        ? kPreviousCookedModelSchemaVersion
                        : clustered
                            ? kClusteredCookedModelSchemaVersion
                        : referenceTextures
                            ? kReferencedCookedModelSchemaVersion
                            : kCookedModelSchemaVersion,
                    textureReferences);
            if (referenceTextures && !hasCookErrors(product.diagnostics)) {
                product.children = std::move(textureChildren);
                for (CookChildArtifact& child : clusterChildren) {
                    product.children.push_back(std::move(child));
                }
            }
            product.diagnostics.insert(
                product.diagnostics.end(),
                failed.diagnostics.begin(),
                failed.diagnostics.end());
            reportCookProgress(context, "model-product", 1, 1,
                "Model sections serialized");
            return product;
        } catch (const std::exception& exception) {
            addError(failed.diagnostics, "GLTF_CPU_COOK", "/",
                exception.what());
            return failed;
        }
    }

    void registerGltfModelImporters(ImporterRegistry& registry) {
        registry.registerImporter(std::make_shared<GltfModelImporter>());
        registry.registerImporter(std::make_shared<GltfModelImporter>(
            GltfModelImporterRevision::LegacyLod0V7));
    }

} // namespace Iridium
