#pragma once

// M8b.4 (ADR-0021): streams the pages of clustered geometry into the
// backend's page pool.
//
// Every streamed primitive keeps its root page (its coarsest groups) in the
// pool for as long as it is loaded, so there is always something to draw.
// Each tick the streamer reads what the last retired frame used and wanted
// (IRenderBackend::clusterPageRequests), loads the most wanted absent pages
// on background tasks, uploads them into pool slots through deferred upload
// scopes, publishes a page once its upload is visible, and evicts the pages
// that have gone unused longest when the pool is full.
//
// Invariants it keeps:
//   - a page is resident only while every parent page (the pages holding the
//     coarser clusters above it) is resident, which is what keeps the
//     selection's cut free of holes and of doubly drawn surfaces;
//   - a pool range is written again only when no frame that could read its
//     old page is still executing;
//   - a root page is never evicted.
// The pool begins with a directory of its slots and root pages
// (GeometryClusterPoolHeader), which the resolve's debug views search.
// Main thread only; the load jobs touch nothing but their own storage.

#include "assets/model/ModelClusterRuntime.h"
#include "core/tasks/TaskSystem.h"
#include "renderer/rhi/GeometryClusters.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace Iridium {

    class IRenderBackend;

    class ClusterPageStreamer {
    public:
        struct Settings {
            // The page pool's size; 0 leaves streaming off.
            uint64_t poolBytes = 0;
            // Pages of all streamed primitives together.
            uint32_t maxPages = 1u << 18u;
            // Pages being read and decoded at once.
            uint32_t loadJobs = 16;
            // Page bytes uploaded per tick (one page always goes).
            uint64_t uploadBytesPerTick = 16ull << 20u;
            // A page used within this many ticks is not evicted.
            uint32_t keepTicks = 30;
        };
        struct Statistics {
            uint64_t ticks = 0;
            uint64_t poolBytes = 0;
            uint32_t primitives = 0;
            uint32_t pages = 0;
            uint32_t residentPages = 0;
            uint64_t residentBytes = 0;
            uint64_t rootBytes = 0;
            uint64_t installs = 0;
            uint64_t installedBytes = 0;
            uint64_t evictions = 0;
            uint64_t requests = 0;
            // Wanted pages that found no slot (the pool is in use).
            uint64_t starved = 0;
            uint64_t failedLoads = 0;
            uint32_t peakResidentPages = 0;
            // The last tick: absent pages the view wanted, and bytes uploaded.
            uint32_t wantedPages = 0;
            uint64_t lastUploadBytes = 0;
        };

        ClusterPageStreamer();
        ~ClusterPageStreamer();
        ClusterPageStreamer(const ClusterPageStreamer&) = delete;
        ClusterPageStreamer& operator=(const ClusterPageStreamer&) = delete;

        // False when the backend cannot stream; models then load with every
        // page resident. `tasks` may be null (pages load inline).
        bool create(IRenderBackend& backend, Tasks::TaskSystem* tasks,
            const Settings& settings);
        // Waits for the load jobs; the backend may already be shutting down.
        void shutdown() noexcept;
        [[nodiscard]] bool active() const noexcept { return backend_ != nullptr; }
        void setTaskSystem(Tasks::TaskSystem* tasks) noexcept { tasks_ = tasks; }

        // Registers a streamed primitive and installs its root page. Returns
        // its page table (IRenderBackend::setGeometryClusterPageTable), or
        // GeometryClusterNoPageTable when the pool has no room for it.
        [[nodiscard]] uint32_t add(std::shared_ptr<const ModelClusterStreamSource> source);
        void remove(uint32_t table) noexcept;
        // Once per frame. Uploads at most `uploadBudgetBytes` of pages (and at
        // most Settings::uploadBytesPerTick; one page always goes) and
        // returns the bytes it uploaded, so the caller can share one upload
        // budget with its other streams.
        uint64_t tick(uint64_t uploadBudgetBytes = ~uint64_t{ 0 });
        [[nodiscard]] const Statistics& statistics() const noexcept { return statistics_; }

    private:
        enum class PageState : uint8_t { Absent, Loading, Uploading, Resident };
        struct Page {
            PageState state = PageState::Absent;
            bool root = false;
            // Children that are not absent: such a page cannot be evicted.
            uint32_t pins = 0;
            uint32_t offsetUnits = 0;
            uint32_t bytes = 0;
            uint32_t lastUsed = 0;
            uint32_t wantedTick = 0;
            float priority = 0.0f;
            uint64_t ticket = 0;
        };
        struct Primitive {
            std::shared_ptr<const ModelClusterStreamSource> source;
            uint32_t table = GeometryClusterNoPageTable;
            uint32_t generation = 0;
            std::vector<Page> pages;
        };
        struct Candidate {
            uint32_t primitive = 0;
            uint32_t page = 0;
            float priority = 0.0f;
        };
        struct PendingFree {
            uint64_t serial = 0;
            uint64_t offset = 0;
            uint64_t bytes = 0;     // 0: a slot
        };
        class LoadJob;

        void want(uint32_t primitive, uint32_t page, float priority);
        void setAbsent(Primitive& primitive, uint32_t page) noexcept;
        void pinParents(Primitive& primitive, uint32_t page, int delta) noexcept;
        [[nodiscard]] bool parentsResident(const Primitive& primitive,
            uint32_t page) const noexcept;
        // No parent is absent (each is resident or on its way).
        [[nodiscard]] bool parentsPresent(const Primitive& primitive,
            uint32_t page) const noexcept;
        [[nodiscard]] bool takeSlot(uint64_t& offset);
        // Withdraws up to `count` of the pages unused longest.
        void evict(uint32_t count);
        [[nodiscard]] bool takeRootRange(uint64_t bytes, uint64_t& offset);
        void release(uint64_t offset, uint64_t rootBytes);

        IRenderBackend* backend_ = nullptr;
        Tasks::TaskSystem* tasks_ = nullptr;
        Settings settings_;
        Statistics statistics_;
        std::vector<Primitive> primitives_;
        // Page table id to primitive.
        std::vector<uint32_t> tablePrimitive_;
        std::vector<std::unique_ptr<LoadJob>> jobs_;
        std::vector<Candidate> candidates_;
        std::vector<Candidate> uploading_;
        std::vector<PendingFree> pendingFrees_;
        std::vector<uint64_t> freeSlots_;
        std::vector<PendingFree> freeRoots_;
        // Slots are handed out upwards from the start of the pool, root
        // ranges downwards from its end.
        uint64_t slotEnd_ = 0;
        uint64_t rootBegin_ = 0;
        // The pool's directory (GeometryClusterPoolHeader): where the slots
        // begin, and the root pages sorted by start.
        uint64_t poolStart_ = 0;
        uint32_t slotCount_ = 0;
        std::vector<GeometryClusterPoolRoot> rootDirectory_;
        bool rootDirectoryDirty_ = false;
        uint64_t completedSerial_ = 0;
        uint64_t frameSerial_ = 0;
        uint32_t tick_ = 0;
    };

} // namespace Iridium
