#pragma once

// Internal to the glTF model importer's translation units (GltfModelImporter,
// GltfModelImporterParse, GltfEmbeddedTextureViews, GltfTriangleTopology and
// GltfImporterInternal .cpp); M7.9.1c.3 split them out of one 3,500-line file.
// Not part of the asset API.

#include "assets/cooker/CookTypes.h"
#include "assets/cooker/ImporterRegistry.h"
#include "assets/model/GltfParsedIntermediate.h"
#include "assets/model/ModelProduct.h"
#include "material/SourceMaterial.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace Iridium {

    class TextureImporter;

} // namespace Iridium

namespace Iridium::gltf_import {

    using Json = nlohmann::ordered_json;

    // M7.9.1a: schema 3 carries vertex and index arrays as binary blocks
    // (GltfParsedIntermediate.h); schema 2 wrote one JSON object per vertex.
    inline constexpr uint32_t kParsedDocumentSchema = 3;

    // Pinned identity of the vendored glTF parser (a Tool dependency).
    inline constexpr const char* kFastgltfToolId =
        "fastgltf-0.9.0-iridium-vendor";
    inline constexpr const char* kFastgltfToolContentHash =
        "f6f40933a21eb3b2a3e51457a0caecbff74936b6e665ea5af14cf16ca320eb9e";

    using WorkingVertex = GltfWorkingVertex;

    void addDiagnostic(std::vector<CookDiagnostic>& diagnostics,
        CookDiagnosticSeverity severity, std::string code,
        std::string field, std::string message);
    void addError(std::vector<CookDiagnostic>& diagnostics,
        std::string code, std::string field, std::string message);
    [[nodiscard]] std::string hexEncode(std::span<const std::byte> bytes);
    // The glTF JSON document of a .gltf or .glb source.
    [[nodiscard]] nlohmann::json sourceJson(
        std::span<const std::byte> bytes,
        std::stop_token stopToken = {});
    [[nodiscard]] bool finite(const WorkingVertex& vertex);
    [[nodiscard]] ModelCoverage sourceCoverage(SourceAlphaMode value);
    void reportCookProgress(
        const AssetCookContext& context,
        std::string stage,
        uint64_t completed,
        uint64_t total,
        std::string detail) noexcept;

    // One unique embedded texture view (GltfEmbeddedTextureViews.cpp).
    struct EmbeddedTextureViewJob {
        uint32_t outputIndex = 0;
        AssetGuid textureGuid;
        uint32_t sourceImageIndex = 0;
        const ParsedSourceAsset::SubassetPayload* imagePayload = nullptr;
        // M7.9.2f: the normal image a roughness view takes its variance
        // from (paired-normal views only; its hash is in the settings).
        const ParsedSourceAsset::SubassetPayload* pairedNormalPayload = nullptr;
        NormalizedImportSettings settings;
        std::string derivedCookKey;
        std::string imageKey;
    };

    // M7.9.2f (C2): specular anti-aliasing from normal-map variance
    // (GltfRoughnessVariance.cpp). A lobe with a normal map (base:
    // metallic-roughness and normal; clearcoat: clearcoat roughness and
    // clearcoat normal) gets a roughness view whose mips add the normals'
    // variance. The lobe's roughness factor is baked into that view and set
    // to one. A lobe without a roughness texture gets a generated one: a new
    // texture operation on the normal image, with the normal map's UVs.
    struct RoughnessVarianceUse {
        // The roughness operation, in the rewritten material.
        uint32_t operationIndex = 0;
        // The normal map's source image.
        uint32_t normalImageIndex = 0;
        bool generated = false;
        float roughnessFactor = 1.0f;
        float normalScale = 1.0f;
        float strength = 1.0f;
    };

    // Model-level and per-material settings (`specular_antialiasing`).
    // Absent settings mean enabled at strength one.
    [[nodiscard]] float specularAntialiasingStrength(
        const NormalizedImportSettings& settings, const AssetGuid& materialGuid);
    // Validated copy of the `specular_antialiasing` setting, or nothing (with
    // warnings) when it is unusable.
    [[nodiscard]] std::optional<nlohmann::json> normalizeSpecularAntialiasing(
        const nlohmann::json& value, std::vector<CookDiagnostic>& diagnostics);
    // Rewrites `material` (factors, generated operations, content hash) and
    // returns its roughness views. Lobes whose roughness and normal maps use
    // different UVs are skipped with a warning.
    [[nodiscard]] std::vector<RoughnessVarianceUse> planRoughnessVariance(
        CompiledMaterial& material, float strength,
        const std::string& materialKey,
        std::vector<CookDiagnostic>& diagnostics);

    [[nodiscard]] std::string embeddedTextureCookKey(
        const TextureImporter& importer,
        const AssetGuid& textureGuid,
        const ParsedSourceAsset::SubassetPayload& imagePayload,
        const NormalizedImportSettings& settings,
        const CookTarget& target);
    // With emitChildren, `children` receives each view's texture artifact in
    // view order and the cooker (not this function) stores them.
    void cookEmbeddedTextureViews(
        CookedModelProductData& data,
        std::span<const EmbeddedTextureViewJob> jobs,
        const CookTarget& target,
        const AssetCookContext& context,
        std::stop_token stopToken,
        bool emitChildren,
        std::vector<CookChildArtifact>& children,
        std::vector<CookDiagnostic>& diagnostics);

    // GltfTriangleTopology.cpp.
    [[nodiscard]] std::vector<uint32_t> optimizeOpaqueTriangleOrder(
        std::span<const uint32_t> indices,
        std::span<const uint32_t> sourceTriangles,
        size_t vertexCount,
        uint64_t& redundantTriangles,
        uint64_t& cacheMissesSaved);

} // namespace Iridium::gltf_import
