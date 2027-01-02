#pragma once

#include "assets/material/CompiledMaterialProduct.h"
#include "assets/cooker/CookedArtifact.h"
#include "assets/cooker/CookTypes.h"
#include "assets/model/ModelTextureChildren.h"
#include "assets/texture/TextureProduct.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Iridium {

    inline constexpr uint32_t kCookedModelSchemaVersion = 7;
    // M7.9.1c: schema 7 model data whose texture views are child artifacts
    // (MTR1 references instead of the MTX1 payloads). Decodes to the same
    // CookedModelProductData; schema 7 stays the self-contained form.
    inline constexpr uint32_t kReferencedCookedModelSchemaVersion = 8;
    // M8.2: schema 8 data plus an MCR1 section that names each clustered
    // primitive's cluster-DAG child artifact. CookedModelPrimitive::
    // meshletSection is the primitive's index into those references.
    // 10 (M8b.3, ADR-0021): the children are paged and their clusters own
    // their vertices; schema 9 products are rejected and cooked again.
    inline constexpr uint32_t kClusteredCookedModelSchemaVersion = 10;
    [[nodiscard]] constexpr bool referencesChildArtifacts(uint32_t modelSchema) noexcept {
        return modelSchema == kReferencedCookedModelSchemaVersion ||
            modelSchema == kClusteredCookedModelSchemaVersion;
    }
    inline constexpr uint32_t kPreviousCookedModelSchemaVersion = 6;
    inline constexpr uint32_t kLegacyCookedModelSchemaVersion = 5;
    inline constexpr uint32_t kCookedModelIndexSectionSchemaVersion = 2;
    inline constexpr uint32_t kCookedModelManifestSection = 0x4d444d31;   // MDM1
    inline constexpr uint32_t kCookedModelMaterialSection = 0x4d544c31;   // MTL1
    inline constexpr uint32_t kCookedModelTextureViewSection = 0x4d545831; // MTX1
    inline constexpr uint32_t kCookedModelVertexSection = 0x4d445631;     // MDV1
    inline constexpr uint32_t kCookedModelIndexSection = 0x4d444931;      // MDI1
    inline constexpr uint32_t kCookedModelRtPositionSection = 0x4d445031; // MDP1
    inline constexpr uint32_t kCookedModelRtIndexSection = 0x4d445231;    // MDR1
    inline constexpr uint32_t kCookedModelLodSection = 0x4d444c31;        // MDL1
    inline constexpr uint32_t kCookedModelLodSectionSchemaVersion = 1;
    inline constexpr uint32_t kNoModelSection = std::numeric_limits<uint32_t>::max();
    inline constexpr uint32_t kCookedModelVertexStride = 72;

    enum class ModelPrimitiveTopology : uint8_t {
        Triangles,
        TriangleStrip,
        TriangleFan,
        Lines,
        LineStrip,
        Points,
    };

    enum class ModelWinding : uint8_t {
        CounterClockwise,
        Clockwise,
    };

    enum class ModelCoverage : uint8_t {
        Opaque,
        Masked,
        Transparent,
    };

    enum class ModelIndexFormat : uint8_t {
        UInt16,
        UInt32,
    };

    enum ModelAttributeBits : uint32_t {
        ModelAttributePosition = 1u << 0,
        ModelAttributeColor0 = 1u << 1,
        ModelAttributeNormal = 1u << 2,
        ModelAttributeTexCoord0 = 1u << 3,
        ModelAttributeTangent = 1u << 4,
        ModelAttributeTexCoord1 = 1u << 5,
    };

    enum ModelPrimitiveFlagBits : uint32_t {
        ModelPrimitiveDoubleSided = 1u << 0,
        ModelPrimitiveMirroredTransform = 1u << 1,
        ModelPrimitiveGeneratedTangent = 1u << 2,
    };

    enum ModelRtGeometryFlagBits : uint32_t {
        ModelRtBuildInput = 1u << 0,
        ModelRtOpaque = 1u << 1,
        ModelRtAllowAnyHit = 1u << 2,
    };

    struct CookedModelVertex {
        std::array<float, 3> position{};
        std::array<float, 4> color{ 1.0f, 1.0f, 1.0f, 1.0f };
        std::array<float, 3> normal{};
        std::array<float, 2> texCoord0{};
        std::array<float, 4> tangent{};
        std::array<float, 2> texCoord1{};

        bool operator==(const CookedModelVertex&) const = default;
    };

    struct CookedModelBounds {
        std::array<float, 3> aabbMin{};
        std::array<float, 3> aabbMax{};
        std::array<float, 3> sphereCenter{};
        float sphereRadius = 0.0f;

        bool operator==(const CookedModelBounds&) const = default;
    };

    struct CookedModelPrimitive {
        AssetGuid sourcePrimitiveGuid;
        AssetGuid primitiveGuid;
        AssetGuid materialGuid;
        std::string sourceKey;
        uint32_t sourceNode = 0;
        uint32_t sourceMesh = 0;
        uint32_t sourcePrimitive = 0;
        uint32_t attributeMask = ModelAttributePosition;
        uint64_t firstVertex = 0;
        uint64_t vertexCount = 0;
        uint64_t firstIndex = 0;
        uint64_t indexCount = 0;
        uint64_t rtFirstPosition = 0;
        uint64_t rtPositionCount = 0;
        uint64_t rtFirstIndex = 0;
        uint64_t rtIndexCount = 0;
        ModelPrimitiveTopology topology = ModelPrimitiveTopology::Triangles;
        ModelWinding winding = ModelWinding::CounterClockwise;
        ModelCoverage coverage = ModelCoverage::Opaque;
        ModelIndexFormat indexFormat = ModelIndexFormat::UInt32;
        uint32_t flags = 0;
        uint32_t rtFlags = ModelRtBuildInput | ModelRtOpaque;
        uint32_t lodSection = kNoModelSection;
        uint32_t meshletSection = kNoModelSection;
        CompiledTransparencyPolicy transparency;
        CookedModelBounds bounds;

        bool operator==(const CookedModelPrimitive&) const = default;
    };

    struct CookedModelManifest {
        uint32_t schemaVersion = kCookedModelSchemaVersion;
        uint32_t vertexStride = kCookedModelVertexStride;
        uint64_t vertexCount = 0;
        uint64_t indexCount = 0;
        uint64_t rtPositionCount = 0;
        uint64_t rtIndexCount = 0;
        TransparencyExecutionMode transparencyExecutionMode =
            TransparencyExecutionMode::Classified;
        std::vector<CookedModelPrimitive> primitives;

        bool operator==(const CookedModelManifest&) const = default;
    };

    struct CookedModelLodLevel {
        // Index into CookedModelManifest::primitives. Level zero names the
        // canonical base primitive; later levels name distinct stable child
        // primitives and inherit the base material/consumer semantics.
        uint32_t primitiveIndex = 0;
        float geometricError = 0.0f;

        bool operator==(const CookedModelLodLevel&) const = default;
    };

    struct CookedModelLodChain {
        uint32_t basePrimitiveIndex = 0;
        std::vector<CookedModelLodLevel> levels;

        bool operator==(const CookedModelLodChain&) const = default;
    };

    struct CookedModelTextureBinding {
        uint32_t operationIndex = 0;
        uint32_t sourceImageIndex = 0;
        uint32_t textureViewIndex = 0;
        AssetGuid textureGuid;

        bool operator==(const CookedModelTextureBinding&) const = default;
    };

    struct CookedModelTextureView {
        AssetGuid textureGuid;
        uint32_t sourceImageIndex = 0;
        std::string viewKey;
        CookedTextureManifest manifest;
        std::vector<std::byte> payload;

        bool operator==(const CookedModelTextureView&) const = default;
    };

    // M8.2: one clustered primitive's cluster DAG, stored as a child artifact
    // (assets/model/ModelClusterProduct.h). The counts let a consumer size
    // buffers before it fetches the child.
    struct CookedModelClusterReference {
        uint32_t primitiveIndex = 0;
        uint32_t clusterCount = 0;
        uint32_t groupCount = 0;
        uint32_t nodeCount = 0;
        uint32_t levelCount = 0;
        // Vertices over all clusters (each cluster owns its own).
        uint32_t vertexCount = 0;
        uint32_t localIndexCount = 0;
        uint32_t maxTriangles = 0;
        uint32_t maxVertices = 0;
        uint32_t pageCount = 0;
        std::string cookKey;
        std::string artifactHash;

        bool operator==(const CookedModelClusterReference&) const = default;
    };

    // M8.3: a model's cluster DAGs in GPU layout (renderer/rhi/
    // GeometryClusters.h), built when the product is read with
    // CookedModelReadOptions::loadClusters. Never serialized.
    struct ModelClusterStreamSource;
    struct CookedModelClusterRuntime {
        struct Range {
            uint32_t primitiveIndex = 0;
            uint64_t byteOffset = 0;
            uint32_t clusterCount = 0;
            // Nodes on the longest root-to-leaf path of the hierarchy.
            uint32_t hierarchyDepth = 0;
            // M8b.4: the page table's byte offset within the primitive's blob.
            uint32_t pageTableOffset = 0;
            // M8b.4 streaming: set when the primitive's pages are streamed
            // (the blob then holds only its index).
            std::shared_ptr<const ModelClusterStreamSource> stream;
        };
        std::vector<std::byte> blob;
        std::vector<Range> ranges;
    };

    struct CookedModelMaterial {
        AssetGuid materialGuid;
        std::string sourceKey;
        CompiledMaterial compiled;
        std::vector<CookedModelTextureBinding> textureBindings;

        bool operator==(const CookedModelMaterial& other) const;
    };

    struct CookedModelProductData {
        CookedModelManifest manifest;
        std::vector<CookedModelMaterial> materials;
        std::vector<CookedModelTextureView> textureViews;
        std::vector<CookedModelVertex> vertices;
        std::vector<uint32_t> indices;
        std::vector<std::array<float, 3>> rtPositions;
        std::vector<uint32_t> rtIndices;
        std::vector<CookedModelLodChain> lodChains;
        // Schema 9 only; empty otherwise.
        std::vector<CookedModelClusterReference> clusterReferences;
        // Runtime only (see CookedModelClusterRuntime); null unless requested.
        std::shared_ptr<const CookedModelClusterRuntime> clusterRuntime;

        bool operator==(const CookedModelProductData&) const = default;
    };

    struct CookedModelReadResult {
        std::optional<CookedModelProductData> data;
        std::vector<CookDiagnostic> diagnostics;
        // Schema 8: each texture view's child, in view order (else empty).
        std::vector<CookedModelTextureChild> textureChildren;

        [[nodiscard]] bool valid() const noexcept {
            return data.has_value() && !hasCookErrors(diagnostics);
        }
    };

    [[nodiscard]] std::vector<std::byte> serializeModelManifest(
        const CookedModelManifest& manifest);
    [[nodiscard]] std::optional<CookedModelManifest> readModelManifest(
        std::span<const std::byte> bytes,
        std::vector<CookDiagnostic>& diagnostics);
    [[nodiscard]] std::vector<std::byte> serializeModelMaterials(
        std::span<const CookedModelMaterial> materials);
    [[nodiscard]] std::optional<std::vector<CookedModelMaterial>>
        readModelMaterials(
            std::span<const std::byte> bytes,
            std::vector<CookDiagnostic>& diagnostics);
    [[nodiscard]] std::vector<std::byte>
        serializeModelTextureViews(
            std::span<const CookedModelTextureView> views);
    [[nodiscard]] std::string calculateModelTextureViewKey(
        const CookedModelTextureView& view);
    [[nodiscard]] std::optional<
        std::vector<CookedModelTextureView>>
        readModelTextureViews(
            std::span<const std::byte> bytes,
            std::vector<CookDiagnostic>& diagnostics);
    [[nodiscard]] std::vector<std::byte> serializeModelVertices(
        std::span<const CookedModelVertex> vertices);
    [[nodiscard]] std::vector<std::byte> serializeModelIndices(
        std::span<const uint32_t> indices);
    [[nodiscard]] std::vector<std::byte> serializeModelRtPositions(
        std::span<const std::array<float, 3>> positions);
    [[nodiscard]] std::vector<std::byte> serializeModelLodChains(
        std::span<const CookedModelLodChain> chains);
    [[nodiscard]] std::optional<std::vector<CookedModelVertex>> readModelVertices(
        std::span<const std::byte> bytes,
        std::vector<CookDiagnostic>& diagnostics);
    [[nodiscard]] std::optional<std::vector<uint32_t>> readModelIndices(
        std::span<const std::byte> bytes,
        std::vector<CookDiagnostic>& diagnostics,
        std::string field = "/indices");
    [[nodiscard]] std::optional<std::vector<std::array<float, 3>>>
        readModelRtPositions(
            std::span<const std::byte> bytes,
            std::vector<CookDiagnostic>& diagnostics);
    [[nodiscard]] std::optional<std::vector<CookedModelLodChain>>
        readModelLodChains(
            std::span<const std::byte> bytes,
            std::vector<CookDiagnostic>& diagnostics);
    // Canonical consumers (including thumbnails) draw LOD0 only; alternate
    // children are consumed exclusively through their explicit chain.
    [[nodiscard]] std::vector<bool> makeCookedModelLodChildMask(
        const CookedModelProductData& data);
    [[nodiscard]] std::vector<CookDiagnostic> validateModelProduct(
        const CookedModelProductData& data);
    // Schema 8 and 9 output needs one child per texture view (its CookKey and
    // artifact hash); schemas 6 and 7 embed the payloads and take none.
    // Schema 9 is required exactly when data.clusterReferences is not empty.
    [[nodiscard]] CookProduct makeCookedModelProduct(
        const CookedModelProductData& data,
        uint32_t outputSchemaVersion = kCookedModelSchemaVersion,
        std::span<const CookedModelTextureChild> textureChildren = {});
    // Schema 8 parents resolve their texture children through `resolver`
    // (MODEL_TEXTURE_CHILD_MISSING without one).
    struct CookedModelReadOptions {
        // M8.3: also fetch a schema 10 model's cluster children and build
        // CookedModelProductData::clusterRuntime. Unavailable children are
        // not an error: those primitives keep the indexed path.
        bool loadClusters = false;
        // M8b.4: build only each primitive's cluster index; the streamer
        // brings its pages into the backend's page pool.
        bool streamClusterPages = false;
    };
    [[nodiscard]] CookedModelReadResult readCookedModelProduct(
        const CookedArtifact& artifact,
        const CookedArtifactResolver* resolver = nullptr,
        const CookedModelReadOptions& options = {});

} // namespace Iridium
