#pragma once

// M7.9.1b: per-primitive LOD generation results memoized in the cooker's
// derived-data cache. A child entry's CookKey hashes only what
// generateModelLods reads (the primitive's LOD0 vertices and local indices,
// the LOD settings and the generator ABI version), so material-only and
// texture edits reuse every primitive's LOD levels and a one-primitive edit
// regenerates only that primitive. The parent product bytes do not depend on
// whether an entry hit: a hit replays exactly what generation returned.

#include "assets/cooker/CookTypes.h"
#include "assets/model/ModelLodGenerator.h"

#include <atomic>
#include <cstdint>

namespace Iridium {

    class DerivedDataCache;

    class DerivedDataModelLodCache final : public ModelLodLevelCache {
    public:
        DerivedDataModelLodCache(DerivedDataCache& cache, CookTarget target);

        [[nodiscard]] std::string key(const CookedModelPrimitive& base,
            std::span<const CookedModelVertex> vertices,
            std::span<const uint32_t> localTriangleIndices,
            const ModelLodGenerationSettings& settings) override;
        [[nodiscard]] std::optional<ModelLodLevelSet> find(std::string_view key,
            const CookedModelPrimitive& base) override;
        void store(std::string_view key, const CookedModelPrimitive& base,
            const ModelLodLevelSet& levels) override;

        [[nodiscard]] uint64_t hits() const noexcept { return hits_.load(); }
        [[nodiscard]] uint64_t misses() const noexcept { return misses_.load(); }

    private:
        DerivedDataCache& cache_;
        CookTarget target_;
        std::atomic_uint64_t hits_{ 0 };
        std::atomic_uint64_t misses_{ 0 };
    };

    // The child entry's payload encoding (exposed for tests).
    [[nodiscard]] std::vector<std::byte> encodeModelLodLevelSet(const ModelLodLevelSet& levels);
    // Nothing on a malformed payload.
    [[nodiscard]] std::optional<ModelLodLevelSet> decodeModelLodLevelSet(
        std::span<const std::byte> bytes);

} // namespace Iridium
