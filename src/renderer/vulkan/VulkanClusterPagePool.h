#pragma once

// M8b.4 (ADR-0021): the page pool of streamed cluster geometry.
//
//   - One device-local buffer holds the pages of every streamed primitive.
//     The streamer (asset layer) decides what lives where: it uploads page
//     bytes to byte offsets of its choosing and publishes each page's place.
//   - A page table per frame slot says where each page is, so the selection,
//     the rasterizers and the resolve of one frame agree. Every streamed
//     primitive owns a contiguous range of entries. The CPU keeps the master
//     copy. The table the shaders use is device-local (every cluster test
//     reads it; from host memory that cost 13% of a dense scene's frame):
//     beginFrame writes the master copy into the slot's host staging buffer
//     and recordFrameBegin copies that into the table.
//   - The selection writes one request word per page into the slot's table
//     (GeometryClusterPageEntry::request). recordFrameEnd copies the table
//     back into the staging buffer; beginFrame reads the slot's words from
//     it first: the slot's previous frame has retired by then. This is the
//     engine's one GPU readback; its size is fixed by the table's capacity.
//
// A range of the pool may be written again once no frame that saw its old
// page can still be executing: the caller compares the pool's frameSerial at
// the time it withdrew the page with completedSerial.
// Main thread only.

#include "VulkanFrameScheduler.h"
#include "VulkanResourceAllocator.h"
#include "renderer/rhi/GeometryClusters.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace Iridium {

    class VulkanUploadContext;

    class VulkanClusterPagePool {
    public:
        static constexpr uint32_t FrameCount = VulkanFrameScheduler::FramesInFlight;
        // Requests kept per frame (the highest priorities).
        static constexpr uint32_t MaxRequests = 1u << 16u;

        // False (and no pool) without buffer device addresses.
        bool create(VulkanResourceAllocator& allocator, VulkanUploadContext& uploads,
            VulkanFrameScheduler& scheduler, uint64_t bytes, uint32_t maxPages);
        void destroy() noexcept;

        [[nodiscard]] bool active() const noexcept { return pool_.isValid(); }
        [[nodiscard]] VkDeviceAddress address() const noexcept { return address_; }
        [[nodiscard]] GeometryClusterPagePoolState state() const noexcept;

        // A table of firstClusters.size() pages, none resident; its id, or
        // GeometryClusterNoPageTable when the pool is absent or full.
        [[nodiscard]] uint32_t registerTable(std::span<const uint32_t> firstClusters);
        void releaseTable(uint32_t table) noexcept;
        // offsetUnits: the page's place in the pool in units of
        // GeometryClusterPageAlignment bytes, or 0 to withdraw it. Frames
        // begun after the call see it.
        void setPage(uint32_t table, uint32_t page, uint32_t offsetUnits) noexcept;
        void upload(uint64_t byteOffset, std::span<const std::byte> bytes);

        // Once per frame, after the slot's fence has been waited for.
        void beginFrame(uint32_t frame) noexcept;
        // In the frame's command buffer, outside a render pass: before its
        // first pass, and after its last pass that selects clusters.
        void recordFrameBegin(VkCommandBuffer commands, uint32_t frame) noexcept;
        void recordFrameEnd(VkCommandBuffer commands, uint32_t frame) noexcept;
        [[nodiscard]] VkDeviceAddress tableAddress(uint32_t frame,
            uint32_t table) const noexcept {
            return tableAddresses_[frame] +
                uint64_t{ table } * sizeof(GeometryClusterPageEntry);
        }
        // What the frame read by the last beginFrame said, highest priority
        // first; and how many more it said than MaxRequests.
        [[nodiscard]] std::span<const GeometryClusterPageRequest> requests() const noexcept {
            return requests_;
        }
        [[nodiscard]] uint32_t droppedRequests() const noexcept { return droppedRequests_; }
        // Advances when a page that a caster view (a shadow map, a probe
        // capture) wanted while it was absent has become resident in the
        // table the current frame reads. Shadow and probe caches add it to
        // their caster revisions: a cached map drawn without the page is
        // drawn again. It follows the frame's table, not the master copy: a
        // page published after beginFrame counts a frame later. A withdrawn
        // page changes nothing a cached map already holds.
        [[nodiscard]] uint64_t residencyRevision() const noexcept { return frameRevision_; }

    private:
        struct Range {
            uint32_t first = 0;
            uint32_t count = 0;
        };

        VulkanResourceAllocator* allocator_ = nullptr;
        VulkanUploadContext* uploads_ = nullptr;
        VulkanFrameScheduler* scheduler_ = nullptr;
        VulkanBufferResource pool_;
        VkDeviceAddress address_ = 0;
        std::array<VulkanBufferResource, FrameCount> tables_;
        std::array<VkDeviceAddress, FrameCount> tableAddresses_{};
        // Host side of each slot's table: the master copy on its way in, the
        // frame's table (with its request words) on its way back. recorded_
        // is the entries the slot's last frame copied back.
        std::array<VulkanBufferResource, FrameCount> staging_;
        std::array<uint32_t, FrameCount> recorded_{};
        uint32_t frameEntries_ = 0;
        // The master page table, the table each entry belongs to (its first
        // entry; GeometryClusterNoPageTable when free), and the free ranges.
        std::vector<GeometryClusterPageEntry> master_;
        std::vector<uint32_t> owner_;
        // Absent pages a caster view has wanted (GeometryClusterPageEntry::
        // casterRequest), until they are published.
        std::vector<uint8_t> casterWanted_;
        std::vector<Range> free_;
        std::vector<Range> live_;
        uint32_t highWater_ = 0;
        std::vector<GeometryClusterPageRequest> requests_;
        uint32_t droppedRequests_ = 0;
        uint64_t residencyRevision_ = 0;
        uint64_t frameRevision_ = 0;
    };

} // namespace Iridium
