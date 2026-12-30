#pragma once

// M8.3: turns cooked cluster DAGs into the GPU layout of
// renderer/rhi/GeometryClusters.h, one blob per clustered primitive packed
// into a single stream for the model's geometry arena.

#include "assets/cooker/CookedArtifactResolver.h"
#include "assets/model/ModelClusterBuilder.h"
#include "assets/model/ModelProduct.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace Iridium {

    // Appends one primitive's blob (padded to 16 bytes) and returns its offset.
    // M8b.4: only the first `residentPages` pages are stored (at least the
    // root page); the others are marked absent in the page table.
    [[nodiscard]] uint64_t appendGeometryClusterBlob(std::vector<std::byte>& stream,
        const ModelClusterDag& dag, uint32_t residentPages = 0xffffffffu);

    // Fetches every cluster child of a schema 10 model and builds its stream.
    // A child that is missing or invalid leaves that primitive without
    // clusters (it stays on the indexed path); nothing when no child resolves.
    // M8b.4: pageBudgetBytes (0: everything) limits the pages kept resident
    // for the model, shared between its primitives by their size; each keeps
    // its root page and a prefix of its pages (coarsest first).
    [[nodiscard]] std::shared_ptr<const CookedModelClusterRuntime> loadModelClusterRuntime(
        const CookedModelProductData& data, const CookedArtifactResolver* resolver,
        uint64_t pageBudgetBytes = 0);

} // namespace Iridium
