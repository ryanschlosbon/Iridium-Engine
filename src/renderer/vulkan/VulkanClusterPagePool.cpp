#include "VulkanClusterPagePool.h"

#include "VulkanUploadContext.h"

#include <algorithm>
#include <cstring>

namespace Iridium {

    bool VulkanClusterPagePool::create(VulkanResourceAllocator& allocator,
        VulkanUploadContext& uploads, VulkanFrameScheduler& scheduler, uint64_t bytes,
        uint32_t maxPages) {
        destroy();
        if (bytes == 0 || maxPages == 0) return false;
        const VkBufferUsageFlags shaderRead = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        allocator_ = &allocator;
        uploads_ = &uploads;
        scheduler_ = &scheduler;
        pool_ = allocator.createBuffer(bytes,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | shaderRead,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false,
            ProfileMemoryCategory::GeometryIndex);
        address_ = allocator.deviceAddress(pool_, shaderRead);
        if (address_ == 0) {
            destroy();
            return false;
        }
        master_.assign(maxPages, {});
        owner_.assign(maxPages, GeometryClusterNoPageTable);
        casterWanted_.assign(maxPages, 0u);
        free_.assign(1, { 0u, maxPages });
        live_.clear();
        live_.reserve(1024);
        requests_.reserve(MaxRequests);
        const VkDeviceSize tableBytes =
            VkDeviceSize{ maxPages } * sizeof(GeometryClusterPageEntry);
        for (uint32_t frame = 0; frame < FrameCount; ++frame) {
            // The table the shaders read and write is device-local: every
            // cluster test reads it. The CPU's side of it is a staging copy.
            tables_[frame] = allocator.createBuffer(tableBytes,
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                    shaderRead,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false, ProfileMemoryCategory::GpuScene);
            tableAddresses_[frame] = allocator.deviceAddress(tables_[frame], shaderRead);
            staging_[frame] = allocator.createBuffer(tableBytes,
                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                // Cached: the CPU reads the whole table back every frame.
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                    VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                true, ProfileMemoryCategory::GpuScene);
            std::memset(staging_[frame].mapped, 0, static_cast<size_t>(tableBytes));
            recorded_[frame] = 0;
        }
        return true;
    }

    void VulkanClusterPagePool::destroy() noexcept {
        if (allocator_ != nullptr) {
            allocator_->destroy(pool_);
            for (VulkanBufferResource& table : tables_) allocator_->destroy(table);
            for (VulkanBufferResource& table : staging_) allocator_->destroy(table);
        }
        pool_ = {};
        tables_ = {};
        staging_ = {};
        recorded_ = {};
        tableAddresses_ = {};
        address_ = 0;
        master_.clear();
        owner_.clear();
        casterWanted_.clear();
        free_.clear();
        live_.clear();
        requests_.clear();
        highWater_ = 0;
        allocator_ = nullptr;
    }

    GeometryClusterPagePoolState VulkanClusterPagePool::state() const noexcept {
        if (!active()) return {};
        return { pool_.size, scheduler_->retireValue(), scheduler_->completedSerial() };
    }

    uint32_t VulkanClusterPagePool::registerTable(std::span<const uint32_t> firstClusters) {
        if (!active() || firstClusters.empty()) return GeometryClusterNoPageTable;
        const uint32_t count = static_cast<uint32_t>(firstClusters.size());
        for (size_t index = 0; index < free_.size(); ++index) {
            Range& range = free_[index];
            if (range.count < count) continue;
            const uint32_t first = range.first;
            range.first += count;
            range.count -= count;
            if (range.count == 0) free_.erase(free_.begin() + static_cast<ptrdiff_t>(index));
            for (uint32_t page = 0; page < count; ++page) {
                master_[first + page] = { 0u, firstClusters[page], 0u, 0u };
                owner_[first + page] = first;
                casterWanted_[first + page] = 0u;
            }
            live_.push_back({ first, count });
            highWater_ = (std::max)(highWater_, first + count);
            return first;
        }
        return GeometryClusterNoPageTable;
    }

    void VulkanClusterPagePool::releaseTable(uint32_t table) noexcept {
        const auto found = std::ranges::find(live_, table, &Range::first);
        if (found == live_.end()) return;
        const Range range = *found;
        live_.erase(found);
        for (uint32_t page = 0; page < range.count; ++page) {
            master_[range.first + page] = {};
            owner_[range.first + page] = GeometryClusterNoPageTable;
        }
        // Keep the free list sorted and merged.
        auto place = std::ranges::lower_bound(free_, range.first, {}, &Range::first);
        place = free_.insert(place, range);
        if (place + 1 != free_.end() && place->first + place->count == (place + 1)->first) {
            place->count += (place + 1)->count;
            free_.erase(place + 1);
        }
        if (place != free_.begin() && (place - 1)->first + (place - 1)->count == place->first) {
            (place - 1)->count += place->count;
            free_.erase(place);
        }
    }

    void VulkanClusterPagePool::setPage(uint32_t table, uint32_t page,
        uint32_t offsetUnits) noexcept {
        const uint64_t index = uint64_t{ table } + page;
        if (index >= master_.size() || owner_[index] != table) return;
        if (master_[index].offset == offsetUnits) return;
        master_[index].offset = offsetUnits;
        if (offsetUnits != 0u && casterWanted_[index] != 0u) {
            casterWanted_[index] = 0u;
            ++residencyRevision_;
        }
    }

    void VulkanClusterPagePool::upload(uint64_t byteOffset, std::span<const std::byte> bytes) {
        if (!active()) return;
        // The range is one no frame can still read (see the header): its old
        // contents are discarded.
        uploads_->enqueueBufferRangeUpload(pool_, static_cast<VkDeviceSize>(byteOffset),
            bytes, ResourceState::ShaderResource);
    }

    void VulkanClusterPagePool::beginFrame(uint32_t frame) noexcept {
        if (!active() || frame >= FrameCount) return;
        requests_.clear();
        droppedRequests_ = 0;
        GeometryClusterPageEntry* const entries =
            static_cast<GeometryClusterPageEntry*>(staging_[frame].mapped);
        // The slot's previous frame has retired: the copy of its table it
        // made at its end (recordFrameEnd) holds its final request words.
        const uint32_t readable = recorded_[frame];
        recorded_[frame] = 0;
        for (uint32_t index = 0; index < readable; ++index) {
            const uint32_t word = entries[index].request;
            if (word == 0u || owner_[index] == GeometryClusterNoPageTable) continue;
            if (entries[index].casterRequest != 0u) {
                // Published since that frame: its caster maps lack the page.
                if (master_[index].offset != 0u) ++residencyRevision_;
                else casterWanted_[index] = 1u;
            }
            if (requests_.size() == MaxRequests) {
                ++droppedRequests_;
                continue;
            }
            float priority = 0.0f;
            std::memcpy(&priority, &word, sizeof(priority));
            requests_.push_back({ owner_[index], index - owner_[index], priority });
        }
        std::ranges::sort(requests_, [](const GeometryClusterPageRequest& a,
                const GeometryClusterPageRequest& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            return a.table != b.table ? a.table < b.table : a.page < b.page;
        });
        // This frame's table, with the request words cleared.
        frameRevision_ = residencyRevision_;
        frameEntries_ = highWater_;
        if (highWater_ != 0) {
            std::memcpy(entries, master_.data(),
                size_t{ highWater_ } * sizeof(GeometryClusterPageEntry));
        }
    }

    void VulkanClusterPagePool::recordFrameBegin(VkCommandBuffer commands,
        uint32_t frame) noexcept {
        if (!active() || frame >= FrameCount || frameEntries_ == 0) return;
        const VkBufferCopy region{ 0, 0,
            VkDeviceSize{ frameEntries_ } * sizeof(GeometryClusterPageEntry) };
        vkCmdCopyBuffer(commands, staging_[frame].buffer, tables_[frame].buffer, 1, &region);
        VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }

    void VulkanClusterPagePool::recordFrameEnd(VkCommandBuffer commands,
        uint32_t frame) noexcept {
        if (!active() || frame >= FrameCount || frameEntries_ == 0) return;
        VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        const VkBufferCopy region{ 0, 0,
            VkDeviceSize{ frameEntries_ } * sizeof(GeometryClusterPageEntry) };
        vkCmdCopyBuffer(commands, tables_[frame].buffer, staging_[frame].buffer, 1, &region);
        recorded_[frame] = frameEntries_;
    }

} // namespace Iridium
