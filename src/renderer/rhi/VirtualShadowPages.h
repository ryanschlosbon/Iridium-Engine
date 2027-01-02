#pragma once

// M7.8 / ADR-0022: the production virtual shadow map address space and the records
// the GPU residency passes share with the CPU. Backend-neutral; the GLSL mirror is
// assets/shaders/include/vsm_common.glsl (keep the two in step).
//
// A virtual map is 16,384 x 16,384 texels in 128 x 128 pages of 128 texels, with no
// border. A directional light uses one map per clip level (mip 0 only); a spot light
// one map with eight mips; a point light six. The page table is an array of map
// slots, each a full mip chain of 21,845 entries. The physical pool is a grid of
// 128-texel tiles. Stable identity is (light, projection revision, map, mip, page):
// the CPU owns the light-to-slot assignment and the projection revision, the GPU
// owns the per-page state, and a slot whose projection changed is reset by flag.

#include <glm/mat4x4.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace Iridium::VirtualShadow {

    inline constexpr uint32_t PageTexels = 128;
    inline constexpr uint32_t PagesPerAxis = 128;
    inline constexpr uint32_t VirtualTexels = PageTexels * PagesPerAxis;
    inline constexpr uint32_t MipCount = 8;
    inline constexpr uint32_t MaxClipLevels = 16;
    // Clip level 0 spans 8 m (0.49 mm per texel); each level doubles the span.
    inline constexpr double ClipLevel0SpanMeters = 8.0;
    // A marked receiver also requests the page this many levels coarser.
    inline constexpr uint32_t FallbackLevelOffset = 4;

    // Entries before mip `mip` inside one map slot.
    [[nodiscard]] constexpr uint32_t mipEntryOffset(uint32_t mip) noexcept {
        uint32_t offset = 0;
        for (uint32_t level = 0; level < mip; ++level) {
            const uint32_t axis = PagesPerAxis >> level;
            offset += axis * axis;
        }
        return offset;
    }
    inline constexpr uint32_t EntriesPerSlot = mipEntryOffset(MipCount);
    static_assert(EntriesPerSlot == 21'845);

    // Page-table entry (one uint). Zero is "nothing here".
    //   bits  0..15  physical page index
    //   bits 16..19  levels to step down to the nearest coarser sampleable page
    //                (15: none)
    //   bit  29      pending: allocated, waiting for raster
    //   bit  30      allocated: the physical index is meaningful
    //   bit  31      sampleable
    inline constexpr uint32_t EntryPhysicalMask = 0xffffu;
    inline constexpr uint32_t EntryStepShift = 16;
    inline constexpr uint32_t EntryStepMask = 0xfu;
    inline constexpr uint32_t EntryNoCoarser = 15;
    inline constexpr uint32_t EntryPending = 1u << 29;
    inline constexpr uint32_t EntryAllocated = 1u << 30;
    inline constexpr uint32_t EntrySampleable = 1u << 31;

    // Request stamp (one uint per entry): (frame << 1) | fallback. Written with a
    // max, so a fallback request wins over a plain one in the same frame.
    [[nodiscard]] constexpr uint32_t requestStamp(uint32_t frame, bool fallback) noexcept {
        return (frame << 1u) | (fallback ? 1u : 0u);
    }

    inline constexpr uint32_t FreePageEntry = 0xffffffffu;
    // Ages (frames since last requested) are binned for the eviction order; pages
    // this old or older share the oldest bin.
    inline constexpr uint32_t AgeBins = 15;

    // One physical page. 16 bytes.
    struct PageRecord {
        uint32_t entry = FreePageEntry;   // global page-table entry index, or free
        uint32_t lastRequestFrame = 0;
        int32_t pageX = 0;                // world page (clip levels) or page in mip
        int32_t pageY = 0;
    };
    static_assert(sizeof(PageRecord) == 16);

    enum SlotFlags : uint32_t {
        SlotActive = 1u << 0,
        // The slot's projection changed (or it was reassigned): every page it
        // holds is released this frame before anything is marked.
        SlotReset = 1u << 1,
        SlotDirectional = 1u << 2,
    };

    // One map slot, uploaded each frame. 96 bytes (std430).
    struct alignas(16) SlotRecord {
        glm::mat4 worldToClip{ 1.0f };    // xy in [-1, 1] across the map, z in [0, 1]
        int32_t originPageX = 0;          // clip level: world page of the window's corner
        int32_t originPageY = 0;
        uint32_t flags = 0;
        uint32_t lightIndex = 0;
        float worldUnitsPerTexel = 0.0f;  // clip level: metres per texel
        uint32_t level = 0;               // clip level number (span = 8 m << level)
        uint32_t reserved0 = 0;
        uint32_t reserved1 = 0;
    };
    static_assert(sizeof(SlotRecord) == 96);
    static_assert(offsetof(SlotRecord, originPageX) == 64);
    static_assert(std::is_trivially_copyable_v<SlotRecord>);

    // Per-frame header (uniform block). 80 bytes (std140).
    struct alignas(16) FrameHeader {
        uint32_t frame = 0;               // residency frame counter (never 0)
        uint32_t slotCount = 0;           // slots in the table
        uint32_t poolPages = 0;
        uint32_t rasterBudgetPages = 0;
        uint32_t directionalFirstSlot = 0;
        uint32_t directionalLevelCount = 0;   // 0: no shadowed directional light
        uint32_t directionalFirstLevel = 0;
        float resolutionBias = 0.0f;      // levels added to the density choice
        float pixelAngle = 0.0f;          // radians per output pixel
        uint32_t poolTilesPerRow = 0;
        uint32_t poolTileRows = 0;
        // The light slot of the directional light the levels belong to, plus one
        // (0: none). Lighting samples pages for that light only.
        uint32_t directionalLightSlot = 0;
        // The camera the density choice is made from (marking and sampling use
        // the same distance times pixelAngle).
        float cameraPosition[4]{};
        // Directional filter: x the tangent of the source's angular radius, y the
        // filter taps, z the blocker-search taps, w the largest penumbra radius in
        // texels of the level sampled.
        float directionalFilter[4]{};
    };
    static_assert(sizeof(FrameHeader) == 80);

    // Statistics block, one per frame slot, read back after the slot retires.
    struct Statistics {
        uint32_t frame = 0;
        uint32_t requested = 0;       // entries requested this frame
        uint32_t resident = 0;        // pages owned after allocation
        uint32_t allocated = 0;       // pages given to new requests this frame
        uint32_t evicted = 0;         // of those, pages taken from an older owner
        uint32_t released = 0;        // pages freed by scroll or slot reset
        uint32_t published = 0;       // dirty pages made sampleable this frame
        uint32_t overBudget = 0;      // dirty pages left pending for a later frame
        uint32_t failed = 0;          // requests the pool could not serve
        uint32_t fallbackRequested = 0;
        uint32_t casterCommands = 0;  // indexed caster commands written
        uint32_t casterDeferred = 0;  // dirty pages left pending for command capacity
        uint32_t casterTruncated = 0; // commands dropped from an overfull first page
        uint32_t casterTriangles = 0; // triangles of the caster commands, in units of 64
        uint32_t reserved[2]{};
    };
    static_assert(sizeof(Statistics) == 64);

    // Toroidal index of a world page inside a clip level's 128 x 128 table.
    [[nodiscard]] constexpr uint32_t toroidalPageIndex(int32_t pageX, int32_t pageY) noexcept {
        const uint32_t x = static_cast<uint32_t>(pageX) & (PagesPerAxis - 1u);
        const uint32_t y = static_cast<uint32_t>(pageY) & (PagesPerAxis - 1u);
        return y * PagesPerAxis + x;
    }

    [[nodiscard]] constexpr double clipLevelSpanMeters(uint32_t level) noexcept {
        return ClipLevel0SpanMeters * static_cast<double>(1ull << level);
    }

    // The smallest clip level whose half-span covers `distanceMeters`.
    [[nodiscard]] constexpr uint32_t clipLevelForDistance(double distanceMeters) noexcept {
        uint32_t level = 0;
        while (level + 1u < MaxClipLevels &&
            0.5 * clipLevelSpanMeters(level) < distanceMeters) ++level;
        return level;
    }

    // Classes and block sizes of the count / prefix / scatter passes (vsm_common.glsl).
    inline constexpr uint32_t PageClasses = 16;          // free + 15 age bins
    inline constexpr uint32_t PageInUse = 0xffffffffu;
    inline constexpr uint32_t RequestClasses = 2;        // fallback, then the rest
    inline constexpr uint32_t BlockElements = 1'024;
    inline constexpr uint32_t DirectionalBlocksPerSlot =
        PagesPerAxis * PagesPerAxis / BlockElements;      // mip 0 only
    static_assert(AgeBins + 1 == PageClasses);

    // Header words of the residency work buffer.
    inline constexpr uint32_t HeaderWords = 16;
    inline constexpr uint32_t HeaderAvailable = 0;
    inline constexpr uint32_t HeaderFree = 1;
    inline constexpr uint32_t HeaderRequests = 2;
    inline constexpr uint32_t HeaderFallbackRequests = 3;
    inline constexpr uint32_t HeaderDirty = 4;            // pending pages requested this frame
    inline constexpr uint32_t HeaderFallbackDirty = 5;
    inline constexpr uint32_t HeaderRaster = 6;           // dirty pages drawn this frame
    // VkDrawIndirectCommand of the dirty-tile clear: 6 vertices, HeaderRaster instances.
    inline constexpr uint32_t HeaderClearDraw = 8;

    // The residency work buffer's regions, in words (vsm_work.glsl VsmWorkLayout:
    // the first WorkLayoutPushWords fields are the shaders' push block, in this
    // order).
    inline constexpr uint32_t WorkLayoutPushWords = 10;
    struct WorkLayout {
        uint32_t pageClass = 0;
        uint32_t pageCounts = 0;
        uint32_t available = 0;
        uint32_t requestCounts = 0;
        uint32_t requests = 0;
        uint32_t requestCapacity = 0;
        uint32_t scanFirstSlot = 0;
        uint32_t scanBlocksPerSlot = 0;
        uint32_t dirtyCounts = 0;
        uint32_t dirty = 0;
        // Not pushed.
        uint32_t pageBlocks = 0;
        uint32_t requestBlocks = 0;     // blocks the scan may cover (capacity)
        uint32_t totalWords = 0;
    };

    // `scanSlots` is the most slots one request scan covers.
    [[nodiscard]] constexpr WorkLayout buildWorkLayout(uint32_t poolPages,
        uint32_t scanSlots, uint32_t blocksPerSlot) noexcept {
        WorkLayout layout{};
        layout.pageBlocks = (poolPages + BlockElements - 1u) / BlockElements;
        layout.requestBlocks = scanSlots * blocksPerSlot;
        layout.requestCapacity = poolPages;
        layout.scanBlocksPerSlot = blocksPerSlot;
        uint32_t cursor = HeaderWords;
        layout.pageClass = cursor; cursor += poolPages;
        layout.pageCounts = cursor; cursor += layout.pageBlocks * PageClasses;
        layout.available = cursor; cursor += poolPages;
        layout.requestCounts = cursor; cursor += layout.requestBlocks * RequestClasses;
        layout.requests = cursor; cursor += layout.requestCapacity;
        layout.dirtyCounts = cursor; cursor += layout.pageBlocks * RequestClasses;
        layout.dirty = cursor; cursor += poolPages;
        layout.totalWords = cursor;
        return layout;
    }

    // Pool sizes a project may choose (pages); ADR-0022 section 3.
    inline constexpr std::array<uint32_t, 4> PoolPageChoices{ 2'048, 4'096, 8'192, 16'384 };
    inline constexpr uint32_t DefaultPoolPages = 8'192;
    inline constexpr uint32_t DefaultMapSlots = 256;

    // Indexed casters of the dirty pages (vsm_casters.glsl).
    inline constexpr uint32_t CasterBinLimit = 32;
    inline constexpr uint32_t CasterCommandCapacity = 262'144;
    inline constexpr uint32_t CasterDirtyCapacity = 4'096;
    inline constexpr uint32_t CasterCandidateCapacity = 65'536;
    // vsm_casters.glsl VsmCasterParameters.
    struct CasterParameters {
        uint32_t candidateCount = 0;
        uint32_t binCount = 0;
        uint32_t binCapacity = 0;
        uint32_t dirtyCapacity = 0;
        uint32_t dirty = 0;
        float lodErrorTexels = 0.0f;
        uint32_t transformCount = 0;
        uint32_t instanceCount = 0;
        uint32_t primitiveCount = 0;
        uint32_t geometryCount = 0;
        uint32_t mode = 0;
        uint32_t triangleBudget = 0;
    };
    static_assert(sizeof(CasterParameters) == 48);
    // (The per-frame triangle budget is VirtualShadowSettings::casterTrianglesPerFrame.)

    // The pool's tile grid: 64 x 32, 64 x 64, 128 x 64 or 128 x 128 tiles for 2,048
    // to 16,384 pages (a power of two of pages).
    struct PoolGrid {
        uint32_t tilesPerRow = 0;
        uint32_t tileRows = 0;
    };
    [[nodiscard]] constexpr PoolGrid poolGrid(uint32_t poolPages) noexcept {
        uint32_t tilesPerRow = 1;
        while (tilesPerRow * tilesPerRow < poolPages) tilesPerRow *= 2;
        return { tilesPerRow, (poolPages + tilesPerRow - 1u) / tilesPerRow };
    }

} // namespace Iridium::VirtualShadow
