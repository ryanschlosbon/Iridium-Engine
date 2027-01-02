#pragma once

#include "VulkanResourceAllocator.h"
#include "VulkanStagingRing.h"
#include "renderer/rhi/RenderBackendConfig.h"
#include "renderer/rhi/RenderBackendRuntimeInfo.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Iridium {

    class CpuProfiler;
    class VulkanDeviceLossDiagnostics;

    // Resource uploads (M7R R4d).
    //
    // LegacyBlocking (the pre-R4d path): commands begin lazily on the first
    // enqueue into one graphics command buffer; every upload allocates its own
    // staging buffer; flush submits once, waits on the batch fence and destroys
    // the staging buffers.
    //
    // Otherwise staging bytes come from one persistently mapped ring
    // (UploadStaging, 64 MiB by default); an upload larger than a quarter of
    // the ring, or one the open batch leaves no room for, gets a dedicated
    // staging buffer. Recorded work goes to an upload lane: a command pool, a
    // few command buffers and a timeline semaphore per queue. Ring batches,
    // dedicated staging and command buffers are reused once their lane's
    // timeline has passed the value their batch signalled. When the ring is
    // full the CPU waits for the oldest submitted batch
    // (cpu.renderer.upload_wait).
    //
    // Auto with a separate upload family (R4d.3): uploads into fresh
    // destinations (state Undefined) are recorded on the transfer lane as
    // copy + release (queue-family ownership transfer to graphics, carrying
    // the final layout); the matching acquires are recorded at the start of
    // the next frame command buffer (recordFrameAcquires). Everything else
    // (non-fresh destinations, layout-only transitions) and every upload in
    // Graphics mode records on the graphics lane. submitAsync() submits both
    // lanes without a CPU wait; the frame submission waits on the values
    // recordFrameAcquires returns. flush() stays bounded and blocking (init,
    // target rebuilds, error paths, cleanup).
    //
    // Deferred visibility (M7.9.4c): transfer-lane uploads enqueued inside a
    // beginDeferred/endDeferred scope record on a second transfer batch,
    // submitted after the frame's own, which no frame waits for. Their
    // acquires are recorded by the first frame that begins after that batch
    // has completed (its timeline wait is then already satisfied), or by the
    // next frame once promoted (requireDeferred, requireDeferredFor, flush).
    // Each deferred upload gets a ticket; deferredVisible(ticket) holds once
    // every deferred upload up to it has been acquired. Uploads that do not
    // release from the transfer lane (graphics lane, LegacyBlocking) are never
    // deferred: they are visible as before.
    class VulkanUploadContext final {
    public:
        static constexpr VkDeviceSize DefaultStagingRingBytes =
            VkDeviceSize{ 64 } * 1024 * 1024;
        // Two batches a frame on the transfer lane (M7.9.4c).
        static constexpr uint32_t LaneCommandBufferCount = 8;

        struct Queues {
            VkQueue graphics = VK_NULL_HANDLE;
            uint32_t graphicsFamily = 0;
            VkQueue transfer = VK_NULL_HANDLE;
            uint32_t transferFamily = 0;
        };
        struct Options {
            UploadQueueMode mode = UploadQueueMode::Auto;
            // Without timeline semaphores every mode is LegacyBlocking.
            bool timelineSemaphore = false;
            bool synchronization2 = false;
            VkDeviceSize stagingRingBytes = DefaultStagingRingBytes;
        };

        VulkanUploadContext() = default;
        VulkanUploadContext(const VulkanUploadContext&) = delete;
        VulkanUploadContext& operator=(const VulkanUploadContext&) = delete;

        // The pre-R4d entry point: LegacyBlocking on the graphics queue.
        void init(VkDevice device, VkQueue graphicsQueue, uint32_t graphicsQueueFamily,
            VulkanResourceAllocator& allocator, CpuProfiler* cpuProfiler);
        void init(VkDevice device, const Queues& queues,
            VulkanResourceAllocator& allocator, CpuProfiler* cpuProfiler,
            const Options& options);
        void cleanup();

        void enqueueBufferUpload(VulkanBufferResource& destination, std::span<const std::byte> data,
            ResourceState finalState);
        void enqueueImageUpload(VulkanImageResource& destination, std::span<const std::byte> data,
            ResourceState finalState);
        // M7.9.3e: uploads bytes [byteOffset, byteOffset + data.size()) of a
        // buffer whose range has never been written. Barriers and the
        // queue-family release cover only that range, so a buffer can fill in
        // parts across frames; the caller reads none of it until every part is
        // acquired.
        void enqueueBufferRangeUpload(VulkanBufferResource& destination,
            VkDeviceSize byteOffset, std::span<const std::byte> data, ResourceState finalState);
        // M7.9.3: uploads mip levels [firstLevel, firstLevel + levelCount) of a
        // one-layer image whose levels in that range have never been written
        // (data in upload ABI order, finest first). Barriers and the queue-family
        // release cover only that range, so other levels can be sampled meanwhile.
        void enqueueImageLevelUpload(VulkanImageResource& destination, uint32_t firstLevel,
            uint32_t levelCount, std::span<const std::byte> data, ResourceState finalState);
        void enqueueTransition(VulkanImageResource& destination, ResourceState state);
        // Bounded and blocking: every upload enqueued so far has completed on
        // return (pending acquires are recorded in a graphics-lane batch).
        void flush();

        // The frame-boundary submit (VulkanVertexBackend::beginFrame): submits
        // the open lane batches, each signalling its timeline, without a CPU
        // wait. LegacyBlocking flushes as before.
        void submitAsync();

        // Timeline values a frame submission must wait on (ALL_COMMANDS);
        // zero values when nothing is pending.
        struct FrameWaits {
            VkSemaphore transferTimeline = VK_NULL_HANDLE;
            uint64_t transferValue = 0;
            VkSemaphore graphicsTimeline = VK_NULL_HANDLE;
            uint64_t graphicsValue = 0;
        };
        // Records the queue-family acquires of every submitted release at the
        // start of `frameCommands` (before any pass) and hands that frame the
        // waits for every batch submitted so far.
        [[nodiscard]] FrameWaits recordFrameAcquires(VkCommandBuffer frameCommands);

        // M7.9.4c deferred visibility (see above). Scopes nest; endDeferred
        // returns the ticket of the latest deferred upload (0 when none).
        void beginDeferred() noexcept { ++deferring_; }
        [[nodiscard]] uint64_t endDeferred() noexcept {
            if (deferring_ != 0) --deferring_;
            return deferredTicket_;
        }
        [[nodiscard]] bool deferredVisible(uint64_t ticket) const noexcept {
            return ticket <= acquiredDeferredTicket_;
        }
        // The next frame acquires every deferred upload up to `ticket`,
        // waiting for it if need be.
        void requireDeferred(uint64_t ticket) noexcept;
        // Promotes the deferred uploads into a resource about to be retired:
        // its retirement then waits for the frame that acquires them.
        void requireDeferredFor(VkBuffer buffer) noexcept;
        void requireDeferredFor(VkImage image) noexcept;
        [[nodiscard]] size_t pendingDeferredBatchCount() const noexcept {
            return submittedDeferred_.size() + (openDeferred_.firstTicket != 0 ? 1u : 0u);
        }

        // The lowest deletion-queue key that keeps a resource alive until the
        // frame waiting on every upload enqueued or submitted so far has
        // completed (0 when no upload is outstanding): that frame is the next
        // one to begin. VulkanFrameScheduler::setRetireFloor.
        [[nodiscard]] uint64_t retireFloor(uint64_t lastSubmittedSerial,
            bool frameRecording) const noexcept;
        static uint64_t retireFloorThunk(const void* user,
            uint64_t lastSubmittedSerial, bool frameRecording) noexcept {
            return static_cast<const VulkanUploadContext*>(user)->retireFloor(
                lastSubmittedSerial, frameRecording);
        }

        [[nodiscard]] bool hasPendingWork() const noexcept;
        // The mode in effect (LegacyBlocking when timelines are unavailable).
        [[nodiscard]] UploadQueueMode mode() const noexcept { return mode_; }
        [[nodiscard]] BackendUploadTelemetry telemetry() const noexcept {
            return {
                totalSubmittedBytes_, totalSubmittedBatches_,
                totalSubmitAndWaitNanoseconds_, ringWaits_,
                dedicatedStagingUploads_, asyncSubmits_
            };
        }

        // ---- device-test introspection (no effect on behaviour) ----------
        [[nodiscard]] const StagingRingAllocator& stagingRing() const noexcept {
            return ring_;
        }
        [[nodiscard]] uint64_t ringWaitCount() const noexcept { return ringWaits_; }
        [[nodiscard]] uint64_t dedicatedStagingCount() const noexcept {
            return dedicatedStagingUploads_;
        }
        [[nodiscard]] size_t liveDedicatedStagingCount() const noexcept {
            return dedicatedStaging_.size();
        }
        // Whether fresh uploads use the separate transfer lane.
        [[nodiscard]] bool usesTransferQueue() const noexcept {
            return lanes_[TransferLane].active();
        }
        [[nodiscard]] uint32_t transferQueueFamily() const noexcept {
            return lanes_[TransferLane].family;
        }
        [[nodiscard]] VkDeviceSize stagingRingBytes() const noexcept {
            return ring_.capacity();
        }
        [[nodiscard]] uint64_t asyncSubmitCount() const noexcept { return asyncSubmits_; }

        // M7.10.D: upload-lane batches carry GPU crash breadcrumbs (start and
        // end of each lane command buffer). Null records none.
        void setDeviceLossDiagnostics(VulkanDeviceLossDiagnostics* diagnostics) noexcept {
            deviceLoss_ = diagnostics;
        }

    private:
        VulkanDeviceLossDiagnostics* deviceLoss_ = nullptr;
        enum LaneIndex : uint32_t { TransferLane = 0, GraphicsLane = 1, LaneCount = 2 };

        struct Lane {
            VkQueue queue = VK_NULL_HANDLE;
            uint32_t family = 0;
            VkCommandPool pool = VK_NULL_HANDLE;
            std::array<VkCommandBuffer, LaneCommandBufferCount> commands{};
            // The timeline value each command buffer's last submission signals.
            std::array<uint64_t, LaneCommandBufferCount> commandValues{};
            uint32_t nextCommand = 0;
            // The command buffer being recorded, or UINT32_MAX.
            uint32_t open = UINT32_MAX;
            // The deferred-visibility batch being recorded (transfer lane).
            uint32_t openDeferred = UINT32_MAX;
            VkSemaphore timeline = VK_NULL_HANDLE;
            uint64_t lastSignaled = 0;
            uint64_t completed = 0;

            [[nodiscard]] bool active() const noexcept { return pool != VK_NULL_HANDLE; }
            [[nodiscard]] bool recording() const noexcept { return open != UINT32_MAX; }
            [[nodiscard]] bool recordingDeferred() const noexcept {
                return openDeferred != UINT32_MAX;
            }
        };

        // Where an upload's queue-family release goes: none (graphics lane),
        // the frame's acquires, or a deferred batch (M7.9.4c).
        enum class Release : uint8_t { None, Frame, Deferred };
        // A deferred transfer batch and the acquires of its releases; value
        // is its transfer timeline value once submitted.
        struct DeferredBatch {
            uint64_t value = 0;
            uint64_t firstTicket = 0;
            uint64_t lastTicket = 0;
            bool promoted = false;
            std::vector<VkBufferMemoryBarrier> buffers;
            std::vector<VkImageMemoryBarrier> images;
        };

        struct DedicatedStaging {
            VulkanBufferResource buffer;
            StagingRetireKey key{};
            bool sealed = false;
        };

        struct StagingSpan {
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceSize offset = 0;
        };

        void initLane(Lane& lane, VkQueue queue, uint32_t family);
        void destroyLane(Lane& lane) noexcept;
        VkCommandBuffer beginLane(Lane& lane);
        VkCommandBuffer beginDeferredLane(Lane& lane);
        // A reset command buffer of the lane, begun (shared by both).
        uint32_t beginLaneCommands(Lane& lane);
        [[nodiscard]] Release releaseFor(bool fresh) const noexcept;
        VkCommandBuffer beginUpload(Release release);
        uint64_t submitCommands(Lane& lane, uint32_t index, VkSemaphore wait,
            uint64_t waitValue);
        void recordBarriers(VkCommandBuffer commands,
            std::span<const VkBufferMemoryBarrier> buffers,
            std::span<const VkImageMemoryBarrier> images);
        [[nodiscard]] bool deferredPromoted() const noexcept;
        // Ends and submits the lane's open command buffer, signalling
        // lastSignaled + 1 (after waiting `wait` >= waitValue when given);
        // returns the value (0 when nothing was open).
        uint64_t submitLane(Lane& lane, VkSemaphore wait = VK_NULL_HANDLE,
            uint64_t waitValue = 0);
        // Submits the open lane batches and seals their staging.
        void submitOpenBatches();
        void recordAcquires(VkCommandBuffer commands);
        void publish(VkCommandBuffer commands, VulkanBufferResource& destination,
            ResourceState finalState, Release release);
        void publish(VkCommandBuffer commands, VulkanBufferResource& destination,
            VkDeviceSize offset, VkDeviceSize size, ResourceState finalState, Release release);
        void publish(VkCommandBuffer commands, VulkanImageResource& destination,
            ResourceState finalState, Release release);
        void publish(VkCommandBuffer commands, VulkanImageResource& destination,
            const VkImageSubresourceRange& range, ResourceState finalState, Release release);
        // Issues the next deferred ticket into the open deferred batch.
        void takeDeferredTicket() noexcept;
        void refreshCompleted() noexcept;
        void waitLaneValue(Lane& lane, uint64_t value);
        void reclaim() noexcept;
        void sealBatch(StagingRetireKey key) noexcept;
        StagingSpan stage(std::span<const std::byte> data, VkDeviceSize alignment);

        void flushLegacy();
        void flushTimeline();
        [[nodiscard]] VkCommandBuffer legacyCommands();
        void enqueueBufferUploadLegacy(VulkanBufferResource& destination,
            std::span<const std::byte> data, ResourceState finalState);
        void enqueueImageUploadLegacy(VulkanImageResource& destination,
            std::span<const std::byte> data, ResourceState finalState);

        VkDevice device_ = VK_NULL_HANDLE;
        VkQueue graphicsQueue_ = VK_NULL_HANDLE;
        uint32_t graphicsQueueFamily_ = 0;
        VulkanResourceAllocator* allocator_ = nullptr;
        UploadQueueMode mode_ = UploadQueueMode::LegacyBlocking;
        bool synchronization2_ = false;

        // LegacyBlocking.
        VkCommandPool commandPool_ = VK_NULL_HANDLE;
        VkCommandBuffer commandBuffer_ = VK_NULL_HANDLE;
        VkFence fence_ = VK_NULL_HANDLE;
        bool batchOpen_ = false;
        std::vector<VulkanBufferResource> stagingBuffers_;

        // Timeline modes.
        std::array<Lane, LaneCount> lanes_{};
        VulkanBufferResource ringBuffer_{};
        StagingRingAllocator ring_;
        std::vector<DedicatedStaging> dedicatedStaging_;
        std::vector<VkBufferImageCopy> imageRegions_;
        uint64_t ringWaits_ = 0;
        uint64_t dedicatedStagingUploads_ = 0;
        uint64_t asyncSubmits_ = 0;
        // Acquires of the releases recorded on the open transfer batch, and of
        // submitted releases no frame or flush has acquired yet.
        std::vector<VkBufferMemoryBarrier> openBufferAcquires_;
        std::vector<VkImageMemoryBarrier> openImageAcquires_;
        std::vector<VkBufferMemoryBarrier> releasedBufferAcquires_;
        std::vector<VkImageMemoryBarrier> releasedImageAcquires_;
        // Submitted lane values no frame submission has waited on yet.
        uint64_t frameWaitTransfer_ = 0;
        uint64_t frameWaitGraphics_ = 0;
        // M7.9.4c deferred visibility.
        uint32_t deferring_ = 0;
        uint64_t deferredTicket_ = 0;
        uint64_t acquiredDeferredTicket_ = 0;
        DeferredBatch openDeferred_;
        std::vector<DeferredBatch> submittedDeferred_;
        // Recorded batches whose acquire lists the next batches reuse.
        std::vector<DeferredBatch> spareDeferred_;
        [[nodiscard]] DeferredBatch takeSpareDeferred() noexcept;
        void recycleDeferred(DeferredBatch& batch) noexcept;
        uint64_t pendingDeferredBytes_ = 0;

        uint64_t pendingBytes_ = 0;
        uint64_t totalSubmittedBytes_ = 0;
        uint64_t totalSubmittedBatches_ = 0;
        uint64_t totalSubmitAndWaitNanoseconds_ = 0;
        CpuProfiler* cpuProfiler_ = nullptr;
    };

} // namespace Iridium
