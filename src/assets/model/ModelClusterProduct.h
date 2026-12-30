#pragma once

// M8.2, M8b.3 (ADR-0021): the cooked form of a primitive's cluster DAG, in
// pages. The child's section holds the always-resident index (groups, nodes
// and the page table), then every page coded losslessly with meshoptimizer's
// vertex codec; each page carries its own CRC-32C. Each clustered
// primitive has one child artifact ("iridium.model-clusters") in the
// derived-data cache. Its CookKey hashes only what the builder reads: the
// primitive's vertices and local indices, the build settings and the builder
// ABI version. A material or texture edit therefore reuses every DAG, and a
// one-primitive edit rebuilds one. The schema 10 parent lists the children in
// its MCR1 section; consumers fetch a DAG only when they need it.

#include "assets/cooker/CookedArtifactResolver.h"
#include "assets/cooker/CookTypes.h"
#include "assets/model/ModelClusterBuilder.h"
#include "assets/model/ModelProduct.h"

#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace Iridium {

    class DerivedDataCache;

    inline constexpr uint32_t kCookedModelClusterReferenceSection = 0x4d435231; // MCR1
    // 2 (M8b.3): references carry the page count.
    inline constexpr uint32_t kCookedModelClusterReferenceSectionSchemaVersion = 2;
    inline constexpr uint32_t kCookedModelClusterSection = 0x4d435031; // MCP1
    // 2 (M8b.1): nodes carry a culling sphere. 3 (M8b.3): paged, clusters own
    // their vertices.
    inline constexpr uint32_t kCookedModelClusterSchemaVersion = 3;
    inline constexpr const char* kCookedModelClusterArtifactType = "iridium.model-clusters";

    [[nodiscard]] std::vector<std::byte> serializeModelClusterReferences(
        std::span<const CookedModelClusterReference> references);
    [[nodiscard]] std::optional<std::vector<CookedModelClusterReference>>
        readModelClusterReferences(std::span<const std::byte> bytes,
            std::vector<CookDiagnostic>& diagnostics);

    // The child's payload. Decoding checks every page's checksum and
    // validates every offset, count and index, so a decoded DAG is safe to
    // hand to the GPU.
    [[nodiscard]] std::vector<std::byte> encodeModelClusterDag(const ModelClusterDag& dag);
    [[nodiscard]] std::optional<ModelClusterDag> decodeModelClusterDag(
        std::span<const std::byte> bytes);
    // True when every offset, count and index is in range and consistent,
    // and everything is stored in page order.
    [[nodiscard]] bool isValidModelClusterDag(const ModelClusterDag& dag) noexcept;

    [[nodiscard]] std::string modelClusterCookKey(const AssetGuid& primitiveGuid,
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelClusterBuildSettings& settings, const CookTarget& target);

    struct ModelClusterChildResult {
        // Empty reference keys mean the build was stopped or produced nothing.
        CookedModelClusterReference reference;
        CookChildArtifact child;
        bool cacheHit = false;
    };

    // Reuses the primitive's child from `cache` when present and valid, else
    // builds it. The caller fills reference.primitiveIndex. The child's bytes
    // are the same whether it was reused or built.
    [[nodiscard]] ModelClusterChildResult buildModelClusterChild(
        DerivedDataCache* cache, const CookTarget& target,
        const AssetGuid& primitiveGuid,
        std::span<const CookedModelVertex> vertices,
        std::span<const uint32_t> localTriangleIndices,
        const ModelClusterBuildSettings& settings, std::stop_token stopToken = {});

    // Fetches and validates one primitive's DAG. MODEL_CLUSTER_CHILD_MISSING
    // when there is no resolver or the child is unavailable.
    [[nodiscard]] std::optional<ModelClusterDag> resolveModelClusterDag(
        const CookedModelClusterReference& reference,
        const CookedModelPrimitive& primitive,
        const CookedArtifactResolver* resolver,
        std::vector<CookDiagnostic>& diagnostics);

} // namespace Iridium
