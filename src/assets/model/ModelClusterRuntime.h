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
    [[nodiscard]] uint64_t appendGeometryClusterBlob(std::vector<std::byte>& stream,
        const ModelClusterDag& dag);

    // Fetches every cluster child of a schema 10 model and builds its stream.
    // A child that is missing or invalid leaves that primitive without
    // clusters (it stays on the indexed path); nothing when no child resolves.
    [[nodiscard]] std::shared_ptr<const CookedModelClusterRuntime> loadModelClusterRuntime(
        const CookedModelProductData& data, const CookedArtifactResolver* resolver);

} // namespace Iridium
