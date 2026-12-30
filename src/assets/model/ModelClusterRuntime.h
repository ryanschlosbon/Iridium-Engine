#pragma once

// M8.3: turns cooked cluster DAGs into the GPU layout of
// renderer/rhi/GeometryClusters.h, one blob per clustered primitive packed
// into a single stream for the model's geometry arena.

#include "assets/cooker/CookedArtifactResolver.h"
#include "assets/model/ModelClusterBuilder.h"
#include "assets/model/ModelClusterProduct.h"
#include "assets/model/ModelProduct.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace Iridium {

    // M8b.4: what the streamer needs to bring a streamed primitive's pages:
    // its index, and where its coded pages are. A child that is a file on
    // disk is read in ranges (path, payloadOffset); one that is not (an
    // in-memory resolver) keeps its payload in `section`. Immutable once
    // built, so worker threads may read it.
    struct ModelClusterStreamSource {
        std::filesystem::path path;
        uint64_t payloadOffset = 0;
        std::vector<std::byte> section;
        ModelClusterIndex index;
        // The page of each group.
        std::vector<uint32_t> groupPages;
    };

    [[nodiscard]] std::vector<uint32_t> modelClusterGroupPages(
        std::span<const ModelClusterPage> pages, size_t groupCount);

    // Appends one primitive's blob (padded to 16 bytes) and returns its offset.
    // Only the first `residentPages` pages are stored (at least the root
    // page); the others are marked absent in the page table.
    [[nodiscard]] uint64_t appendGeometryClusterBlob(std::vector<std::byte>& stream,
        const ModelClusterDag& dag, uint32_t residentPages = 0xffffffffu);
    // A streamed primitive's blob: the index only (hierarchy, groups, each
    // cluster's page). Its pages live in the backend's page pool.
    [[nodiscard]] uint64_t appendGeometryClusterIndexBlob(std::vector<std::byte>& stream,
        const ModelClusterIndex& index, uint32_t& pageTableOffset);
    // One page of a streamed primitive as the GPU holds it (padded to 16
    // bytes), from its decoded data. Safe on any thread.
    void buildGeometryClusterPage(const ModelClusterStreamSource& source, uint32_t page,
        const ModelClusterPageData& data, std::vector<std::byte>& bytes);

    // M8b.4 (ADR-0021): replaces the full-detail mesh of every streamed
    // clustered primitive with its cooked fallback mesh, so the model's
    // vertex and index streams no longer hold geometry the clusters carry.
    // Primitives with a generated LOD chain keep their mesh (their levels
    // share its vertices). True when anything changed; the caller rebuilds
    // what depends on the layout (index formats).
    bool applyModelClusterFallbacks(CookedModelProductData& data);

    // Fetches every cluster child of a schema 10 model and builds its stream.
    // A child that is missing or invalid leaves that primitive without
    // clusters (it stays on the indexed path); nothing when no child resolves.
    // M8b.4: with streamPages only each primitive's index is built, and its
    // range carries the source the streamer reads pages from.
    [[nodiscard]] std::shared_ptr<const CookedModelClusterRuntime> loadModelClusterRuntime(
        const CookedModelProductData& data, const CookedArtifactResolver* resolver,
        bool streamPages = false);

} // namespace Iridium
