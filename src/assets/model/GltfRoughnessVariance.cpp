// M7.9.2f (C2): specular anti-aliasing from normal-map variance for glTF
// materials. The texture side is TextureRoughnessVariance.h.
#include "assets/model/GltfImporterInternal.h"

#include "material/MaterialCompiler.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace Iridium::gltf_import {

    namespace {

        constexpr float kMaximumStrength = 4.0f;

        uint32_t textureBit(SourceTextureSemantic semantic) noexcept {
            return 1u << static_cast<uint32_t>(semantic);
        }

        std::optional<size_t> findOperation(const CompiledMaterial& material,
            SourceTextureSemantic semantic) {
            for (size_t index = 0; index < material.textureOperations.size(); ++index) {
                if (material.textureOperations[index].semantic == semantic) return index;
            }
            return std::nullopt;
        }

        uint32_t uvSet(const CompiledTextureOperation& operation) noexcept {
            return operation.transform.texCoordOverride.value_or(operation.texCoord);
        }

        bool sameUvs(const CompiledTextureOperation& lhs,
            const CompiledTextureOperation& rhs) noexcept {
            return uvSet(lhs) == uvSet(rhs) &&
                lhs.transform.offset.value == rhs.transform.offset.value &&
                lhs.transform.rotation.value == rhs.transform.rotation.value &&
                lhs.transform.scale.value == rhs.transform.scale.value;
        }

        struct Lobe {
            SourceTextureSemantic roughness;
            SourceTextureSemantic normal;
            const char* channels;
            float* factor;
            float normalScale;
            uint32_t* lobeMask;
            const char* name;
        };

        // Reads an optional strength/enabled pair, keeping valid fields.
        nlohmann::json normalizeStrengthEntry(const nlohmann::json& value,
            const std::string& field, std::vector<CookDiagnostic>& diagnostics) {
            nlohmann::json result = nlohmann::json::object();
            if (!value.is_object()) {
                addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                    "GLTF_SPECULAR_AA_TYPE", field,
                    "Specular anti-aliasing settings must be an object and were ignored.");
                return result;
            }
            for (const auto& [key, entry] : value.items()) {
                if (key == "enabled" && entry.is_boolean()) {
                    result["enabled"] = entry.get<bool>();
                } else if (key == "strength" && entry.is_number() &&
                    std::isfinite(entry.get<double>()) &&
                    entry.get<double>() >= 0.0 &&
                    entry.get<double>() <= kMaximumStrength) {
                    result["strength"] = entry.get<float>();
                } else if (key != "materials") {
                    addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                        "GLTF_SPECULAR_AA_FIELD", field + "/" + key,
                        "Unknown or out-of-range specular anti-aliasing field was ignored "
                        "(enabled: boolean; strength: 0 to 4).");
                }
            }
            return result;
        }

    } // namespace

    std::optional<nlohmann::json> normalizeSpecularAntialiasing(
        const nlohmann::json& value, std::vector<CookDiagnostic>& diagnostics) {
        const std::string field = "/specular_antialiasing";
        nlohmann::json result = normalizeStrengthEntry(value, field, diagnostics);
        if (!value.is_object()) return std::nullopt;
        if (const auto materials = value.find("materials"); materials != value.end()) {
            if (!materials->is_object()) {
                addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                    "GLTF_SPECULAR_AA_TYPE", field + "/materials",
                    "Per-material specular anti-aliasing must be a GUID-keyed object.");
            } else {
                nlohmann::json normalized = nlohmann::json::object();
                for (const auto& [guidText, entry] : materials->items()) {
                    const std::optional<AssetGuid> guid = AssetGuid::parse(guidText);
                    if (!guid || guid->isNil()) {
                        addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                            "GLTF_SPECULAR_AA_TARGET_GUID",
                            field + "/materials/" + guidText,
                            "Specular anti-aliasing target is not a stable GUID and was ignored.");
                        continue;
                    }
                    nlohmann::json item = normalizeStrengthEntry(entry,
                        field + "/materials/" + guidText, diagnostics);
                    if (!item.empty()) normalized[guid->toString()] = std::move(item);
                }
                if (!normalized.empty()) result["materials"] = std::move(normalized);
            }
        }
        return result;
    }

    // Off unless the model or the material opts in (owner decision 2026-12-06: against a
    // 4x supersampled reference C2 moved every tested scene further from the truth, so it
    // is an authoring choice, not a default). A material entry overrides the model entry.
    float specularAntialiasingStrength(
        const NormalizedImportSettings& settings, const AssetGuid& materialGuid) {
        bool enabled = false;
        float strength = 1.0f;
        const auto found = settings.values.find("specular_antialiasing");
        if (found == settings.values.end()) return 0.0f;
        const auto apply = [&](const auto& entry) {
            if (const auto value = entry.find("enabled"); value != entry.end())
                enabled = value->template get<bool>();
            if (const auto value = entry.find("strength"); value != entry.end())
                strength = value->template get<float>();
        };
        apply(*found);
        if (const auto materials = found->find("materials"); materials != found->end()) {
            if (const auto entry = materials->find(materialGuid.toString());
                entry != materials->end()) {
                apply(*entry);
            }
        }
        return enabled ? strength : 0.0f;
    }

    std::vector<RoughnessVarianceUse> planRoughnessVariance(
        CompiledMaterial& material, float strength,
        const std::string& materialKey,
        std::vector<CookDiagnostic>& diagnostics) {
        std::vector<RoughnessVarianceUse> uses;
        if (strength <= 0.0f ||
            material.workflow != MaterialWorkflow::MetallicRoughness ||
            material.closureClass == MaterialClosureClass::Unlit ||
            material.closureClass == MaterialClosureClass::Invalid) {
            return uses;
        }
        std::vector<Lobe> lobes{ {
            SourceTextureSemantic::MetallicRoughness, SourceTextureSemantic::Normal,
            "G=roughness, B=metallic", &material.standard.roughnessFactor,
            material.standard.normalScale, nullptr, "base",
        } };
        for (ComplexLobeRecord& record : material.complexLobes) {
            if (ClearcoatLobe* clearcoat = std::get_if<ClearcoatLobe>(&record.data)) {
                lobes.push_back({
                    SourceTextureSemantic::ClearcoatRoughness,
                    SourceTextureSemantic::ClearcoatNormal, "G",
                    &clearcoat->roughnessFactor, clearcoat->normalScale,
                    &clearcoat->textureMask, "clearcoat",
                });
            }
        }

        struct Planned {
            SourceTextureSemantic roughness;
            RoughnessVarianceUse use;
        };
        std::vector<Planned> planned;
        for (const Lobe& lobe : lobes) {
            const std::optional<size_t> normalIndex = findOperation(material, lobe.normal);
            if (!normalIndex) continue;
            const CompiledTextureOperation normal = material.textureOperations[*normalIndex];
            if (!normal.sourceImageIndex) continue;
            // The factor is baked into 8-bit texels anyway; quantizing it
            // first lets factors that store alike share one view.
            RoughnessVarianceUse use{
                .normalImageIndex = *normal.sourceImageIndex,
                .roughnessFactor = std::round(
                    std::clamp(*lobe.factor, 0.0f, 1.0f) * 255.0f) / 255.0f,
                .normalScale = lobe.normalScale,
                .strength = strength,
            };
            if (const std::optional<size_t> roughnessIndex =
                    findOperation(material, lobe.roughness)) {
                const CompiledTextureOperation& roughness =
                    material.textureOperations[*roughnessIndex];
                if (!roughness.sourceImageIndex) continue;
                if (!sameUvs(roughness, normal)) {
                    addDiagnostic(diagnostics, CookDiagnosticSeverity::Warning,
                        "GLTF_SPECULAR_AA_UV_MISMATCH", materialKey,
                        std::string("The ") + lobe.name +
                            " roughness and normal maps use different UVs; that "
                            "lobe keeps its authored roughness (no specular "
                            "anti-aliasing).");
                    continue;
                }
            } else {
                CompiledTextureOperation generated = normal;
                generated.semantic = lobe.roughness;
                generated.channels = lobe.channels;
                generated.transfer = SourceTextureTransfer::Linear;
                generated.scalar = { 1.0f, SourceValueOrigin::FormatDefault };
                const auto position = std::ranges::find_if(material.textureOperations,
                    [&](const CompiledTextureOperation& operation) {
                        return static_cast<uint32_t>(operation.semantic) >
                            static_cast<uint32_t>(lobe.roughness);
                    });
                material.textureOperations.insert(position, std::move(generated));
                material.standard.textureMask |= textureBit(lobe.roughness);
                if (lobe.lobeMask) *lobe.lobeMask |= textureBit(lobe.roughness);
                use.generated = true;
            }
            *lobe.factor = 1.0f;
            planned.push_back({ lobe.roughness, use });
        }
        if (planned.empty()) return uses;
        for (Planned& entry : planned) {
            entry.use.operationIndex = static_cast<uint32_t>(
                *findOperation(material, entry.roughness));
            uses.push_back(entry.use);
        }
        material.contentHash = calculateCompiledMaterialHash(material);
        return uses;
    }

} // namespace Iridium::gltf_import
