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
#include <filesystem>
#include <iosfwd>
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
    // their vertices. 4 (M8b.4): each page lists its parent pages. 5: the
    // indexed fallback mesh. 6: the index carries its own checksum and its
    // size is known from the header (ranged reads).
    inline constexpr uint32_t kCookedModelClusterSchemaVersion = 6;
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

    // M8b.4 streaming: the always-resident part of a child's payload, and its
    // pages one at a time.
    struct ModelClusterPageLocation {
        uint32_t offset = 0;    // from codedOffset
        uint32_t size = 0;
        uint32_t checksum = 0;  // CRC-32C of the coded bytes
        uint32_t reserved = 0;
    };
    struct ModelClusterIndex {
        uint32_t levelCount = 0;
        uint32_t clusterCount = 0;
        uint32_t vertexCount = 0;
        uint32_t localIndexCount = 0;
        std::vector<ModelClusterGroup> groups;
        std::vector<ModelClusterNode> nodes;
        std::vector<ModelClusterPage> pages;
        std::vector<ModelClusterPageLocation> locations;
        // Page p's parents are parents[parentOffsets[p] .. parentOffsets[p + 1]):
        // the other pages holding a cluster that refines to one of p's
        // groups. A page may be resident only when all of them are; each is
        // an earlier page.
        std::vector<uint32_t> parentOffsets;
        std::vector<uint32_t> parents;
        // The indexed fallback mesh (ModelClusterDag::fallbackVertices).
        std::vector<CookedModelVertex> fallbackVertices;
        std::vector<uint32_t> fallbackIndices;
        // Where the coded pages start in the payload.
        uint64_t codedOffset = 0;
    };
    // The payload starts with a header of this many bytes, which says how
    // long the index is (modelClusterIndexBytes): a ranged reader fetches the
    // header, then the index, then pages as they are wanted.
    inline constexpr size_t kModelClusterIndexHeaderBytes = 72;
    [[nodiscard]] std::optional<uint64_t> modelClusterIndexBytes(
        std::span<const std::byte> header);
    // Validates everything but the pages' contents, including the index's
    // own checksum. `bytes` holds at least the index; payloadBytes is the
    // whole payload's size (0: bytes is the whole payload).
    [[nodiscard]] std::optional<ModelClusterIndex> readModelClusterIndex(
        std::span<const std::byte> bytes, uint64_t payloadBytes = 0);
    // One page's clusters (with the DAG's own offsets), vertices and indices.
    struct ModelClusterPageData {
        std::vector<ModelCluster> clusters;
        std::vector<GeometryClusterVertex> vertices;
        std::vector<uint8_t> localIndices;
        // The decoder's working storage, kept between pages.
        std::vector<uint8_t> scratch;
    };
    // `coded` is the page's coded bytes. Checks the checksum, decodes and
    // validates; reuses data's storage. Safe on any thread.
    [[nodiscard]] bool decodeModelClusterPage(const ModelClusterIndex& index,
        uint32_t page, std::span<const std::byte> coded, ModelClusterPageData& data);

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
        const ModelClusterBuildSettings& settings, std::stop_token stopToken = {},
        // M8b.5: when given, receives the DAG's uniform cuts
        // (buildModelClusterCutLevels), the same reused or built.
        std::vector<ModelClusterCutLevel>* cutLevels = nullptr);

    // M8b.4: where a child's payload is in its artifact file, with the
    // index read from it and nothing else: the artifact's header, the
    // index's checksum and later each page's checksum are what is verified
    // (the parent's whole-file hash of the child is not, since that would
    // mean reading all of it). Nothing when the child is not a file.
    struct ModelClusterFileSource {
        std::filesystem::path path;
        uint64_t payloadOffset = 0;
        ModelClusterIndex index;
    };
    [[nodiscard]] std::optional<ModelClusterFileSource> openModelClusterFile(
        const CookedModelClusterReference& reference,
        const CookedArtifactResolver* resolver);
    // The coded bytes of one page, read from the file. Safe on any thread.
    [[nodiscard]] bool readModelClusterPageBytes(const std::filesystem::path& path,
        uint64_t payloadOffset, const ModelClusterIndex& index, uint32_t page,
        std::vector<std::byte>& coded);
    // As above through a file the caller keeps open (one reader at a time).
    [[nodiscard]] bool readModelClusterPageBytes(std::ifstream& input,
        uint64_t payloadOffset, const ModelClusterIndex& index, uint32_t page,
        std::vector<std::byte>& coded);

    // Fetches one primitive's child and returns its payload (the MCP1
    // section) after the container's checks; the pages are not decoded.
    [[nodiscard]] std::optional<std::vector<std::byte>> resolveModelClusterSection(
        const CookedModelClusterReference& reference,
        const CookedModelPrimitive& primitive,
        const CookedArtifactResolver* resolver,
        std::vector<CookDiagnostic>& diagnostics);

    // Fetches and validates one primitive's DAG. MODEL_CLUSTER_CHILD_MISSING
    // when there is no resolver or the child is unavailable.
    [[nodiscard]] std::optional<ModelClusterDag> resolveModelClusterDag(
        const CookedModelClusterReference& reference,
        const CookedModelPrimitive& primitive,
        const CookedArtifactResolver* resolver,
        std::vector<CookDiagnostic>& diagnostics);

} // namespace Iridium
