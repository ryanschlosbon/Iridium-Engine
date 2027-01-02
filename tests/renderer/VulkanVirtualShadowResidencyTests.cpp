// M7.8.1: the virtual shadow residency passes (ADR-0022 section 4) against a serial
// CPU model. The production compute shaders (vsm_age, vsm_finalize, vsm_requests,
// vsm_allocate, vsm_publish, vsm_propagate) run on a headless device over a sequence
// of frames with a scrolling clip stack, a slot reset, a small raster budget and pool
// exhaustion; after every frame the page table, the page records and the statistics
// must equal the model's. The model is the reference: it is never part of a frame.

#include "HeadlessComputeKernel.h"
#include "HeadlessVulkanDevice.h"
#include "TestHarness.h"

#include "renderer/rhi/VirtualShadowPages.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <vector>

namespace {

    using namespace Iridium;
    using namespace Iridium::VirtualShadow;
    using Iridium::Test::HeadlessComputeKernel;
    using Iridium::Test::HeadlessVulkanBuffer;
    using Iridium::Test::HeadlessVulkanDevice;

    std::unique_ptr<HeadlessVulkanDevice> gpu;

    struct Buffer {
        Buffer(VkDeviceSize size, VkBufferUsageFlags usage)
            : value(gpu->createHostBuffer((std::max)(size, VkDeviceSize{ 16 }), usage)),
              bytes(size) {
            std::memset(value.mapped, 0, static_cast<size_t>(size));
        }
        ~Buffer() { gpu->destroy(value); }
        Buffer(const Buffer&) = delete;
        Buffer& operator=(const Buffer&) = delete;
        template<typename T> [[nodiscard]] T* as() { return static_cast<T*>(value.mapped); }
        HeadlessVulkanBuffer value;
        VkDeviceSize bytes;
    };

    template<typename T>
    std::span<const std::byte> bytesOf(const T& value) {
        return std::as_bytes(std::span(&value, 1));
    }

    // --- the serial model ------------------------------------------------------
    struct Model {
        std::vector<uint32_t> table;
        std::vector<uint32_t> stamps;
        std::vector<PageRecord> pages;
    };

    bool inWindow(const SlotRecord& slot, int32_t x, int32_t y) {
        const int32_t localX = x - slot.originPageX, localY = y - slot.originPageY;
        return localX >= 0 && localY >= 0 && localX < static_cast<int32_t>(PagesPerAxis) &&
            localY < static_cast<int32_t>(PagesPerAxis);
    }

    // The world page of a level's table cell (vsmCellWorldPage).
    std::array<int32_t, 2> cellWorldPage(const SlotRecord& slot, uint32_t cellX, uint32_t cellY) {
        const uint32_t mask = PagesPerAxis - 1u;
        return { slot.originPageX + static_cast<int32_t>(
                    (cellX - static_cast<uint32_t>(slot.originPageX)) & mask),
            slot.originPageY + static_cast<int32_t>(
                    (cellY - static_cast<uint32_t>(slot.originPageY)) & mask) };
    }

    Statistics step(Model& model, const FrameHeader& frame, std::span<const SlotRecord> slots,
        const WorkLayout& layout) {
        Statistics stats{};
        const uint32_t pool = frame.poolPages;
        std::vector<uint32_t> classes(pool);
        for (uint32_t page = 0; page < pool; ++page) {
            PageRecord& record = model.pages[page];
            if (record.entry == FreePageEntry) { classes[page] = 0; continue; }
            const SlotRecord& slot = slots[record.entry / EntriesPerSlot];
            bool keep = (slot.flags & SlotActive) != 0 && (slot.flags & SlotReset) == 0;
            if (keep && (slot.flags & SlotDirectional) != 0)
                keep = inWindow(slot, record.pageX, record.pageY);
            if (!keep) {
                model.table[record.entry] = 0;
                record.entry = FreePageEntry;
                ++stats.released;
                classes[page] = 0;
                continue;
            }
            ++stats.resident;
            if ((model.stamps[record.entry] >> 1u) == frame.frame) {
                record.lastRequestFrame = frame.frame;
                classes[page] = PageInUse;
                continue;
            }
            const uint32_t age = (std::min)(frame.frame - record.lastRequestFrame, AgeBins);
            classes[page] = 1u + (AgeBins - (std::max)(age, 1u));
        }
        std::vector<uint32_t> available;
        for (uint32_t pageClass = 0; pageClass < PageClasses; ++pageClass)
            for (uint32_t page = 0; page < pool; ++page)
                if (classes[page] == pageClass) available.push_back(page);

        std::array<std::vector<uint32_t>, RequestClasses> byClass;
        const uint32_t scanEntries = (std::min)(layout.scanBlocksPerSlot * BlockElements,
            EntriesPerSlot);
        for (uint32_t level = 0; level < frame.directionalLevelCount; ++level) {
            const uint32_t slot = layout.scanFirstSlot + level;
            for (uint32_t local = 0; local < scanEntries; ++local) {
                const uint32_t entry = slot * EntriesPerSlot + local;
                const uint32_t stamp = model.stamps[entry];
                if ((stamp >> 1u) != frame.frame) continue;
                ++stats.requested;
                stats.fallbackRequested += stamp & 1u;
                if ((model.table[entry] & EntryAllocated) != 0) continue;
                byClass[1u - (stamp & 1u)].push_back(entry);
            }
        }
        const uint32_t fallback = static_cast<uint32_t>(byClass[0].size());
        std::vector<uint32_t> requests = byClass[0];
        requests.insert(requests.end(), byClass[1].begin(), byClass[1].end());
        const uint32_t requestCount = static_cast<uint32_t>(requests.size());
        const uint32_t availableCount = static_cast<uint32_t>(available.size());
        for (uint32_t index = 0; index < requestCount; ++index) {
            if (index >= layout.requestCapacity || index >= availableCount) {
                ++stats.failed;
                continue;
            }
            const uint32_t entry = requests[index];
            const uint32_t page = available[index];
            if (model.pages[page].entry != FreePageEntry) {
                model.table[model.pages[page].entry] = 0;
                ++stats.evicted;
            }
            const uint32_t slotIndex = entry / EntriesPerSlot;
            const uint32_t local = entry - slotIndex * EntriesPerSlot;
            const auto world = cellWorldPage(slots[slotIndex], local % PagesPerAxis,
                local / PagesPerAxis);
            model.pages[page] = { entry, frame.frame, world[0], world[1] };
            model.table[entry] = EntryAllocated | EntryPending | page;
            ++stats.allocated;
        }
        // The dirty list: pending pages requested this frame, fallback pages first.
        std::array<std::vector<uint32_t>, RequestClasses> dirtyByClass;
        for (uint32_t page = 0; page < pool; ++page) {
            const uint32_t entry = model.pages[page].entry;
            if (entry == FreePageEntry || (model.table[entry] & EntryPending) == 0) continue;
            const uint32_t stamp = model.stamps[entry];
            if ((stamp >> 1u) != frame.frame) continue;
            dirtyByClass[1u - (stamp & 1u)].push_back(page);
        }
        std::vector<uint32_t> dirty = dirtyByClass[0];
        dirty.insert(dirty.end(), dirtyByClass[1].begin(), dirtyByClass[1].end());
        const uint32_t dirtyCount = static_cast<uint32_t>(dirty.size());
        const uint32_t drawn = (std::min)(dirtyCount,
            static_cast<uint32_t>(dirtyByClass[0].size()) + frame.rasterBudgetPages);
        stats.overBudget = dirtyCount - drawn;
        (void)fallback;
        for (uint32_t index = 0; index < drawn; ++index) {
            const uint32_t entry = model.pages[dirty[index]].entry;
            if (entry == FreePageEntry) continue;
            const uint32_t value = model.table[entry];
            if ((value & EntryPending) == 0) continue;
            model.table[entry] = (value & ~EntryPending) | EntrySampleable;
            ++stats.published;
        }
        for (uint32_t level = frame.directionalLevelCount; level-- > 0;) {
            const uint32_t slotIndex = frame.directionalFirstSlot + level;
            for (uint32_t cell = 0; cell < PagesPerAxis * PagesPerAxis; ++cell) {
                uint32_t steps = EntryNoCoarser;
                if (level + 1u < frame.directionalLevelCount) {
                    const auto page = cellWorldPage(slots[slotIndex], cell % PagesPerAxis,
                        cell / PagesPerAxis);
                    const int32_t parentX = page[0] >> 1, parentY = page[1] >> 1;
                    if (inWindow(slots[slotIndex + 1u], parentX, parentY)) {
                        const uint32_t value = model.table[(slotIndex + 1u) * EntriesPerSlot +
                            toroidalPageIndex(parentX, parentY)];
                        if ((value & EntrySampleable) != 0) steps = 1;
                        else {
                            const uint32_t above = (value >> EntryStepShift) & EntryStepMask;
                            steps = above >= EntryNoCoarser - 1u ? EntryNoCoarser : above + 1u;
                        }
                    }
                }
                uint32_t& value = model.table[slotIndex * EntriesPerSlot + cell];
                value = (value & ~(EntryStepMask << EntryStepShift)) | (steps << EntryStepShift);
            }
        }
        return stats;
    }

    // --- the fixture -----------------------------------------------------------
    constexpr uint32_t SlotCount = 4;
    constexpr uint32_t FirstSlot = 1;
    constexpr uint32_t Levels = 3;
    constexpr uint32_t PoolPages = 1'536;     // two blocks, the second half full
    constexpr uint32_t FrameCount = 44;

    struct PushWork {
        std::array<uint32_t, WorkLayoutPushWords> layout{};
        uint32_t mode = 0;
    };
    struct PushFinalize { uint32_t counts, blocks, classes, headerWord; };

    bool testResidencyMatchesModel() {
        const WorkLayout layout = [] {
            WorkLayout value = buildWorkLayout(PoolPages, Levels, DirectionalBlocksPerSlot);
            value.scanFirstSlot = FirstSlot;
            return value;
        }();
        const size_t entries = static_cast<size_t>(SlotCount) * EntriesPerSlot;
        constexpr VkBufferUsageFlags Storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        Buffer frameBuffer(sizeof(FrameHeader), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        Buffer slotBuffer(sizeof(SlotRecord) * SlotCount, Storage);
        Buffer tableBuffer(entries * sizeof(uint32_t), Storage);
        Buffer stampBuffer(entries * sizeof(uint32_t), Storage);
        Buffer pageBuffer(sizeof(PageRecord) * PoolPages, Storage);
        Buffer workBuffer(static_cast<VkDeviceSize>(layout.totalWords) * sizeof(uint32_t), Storage);
        Buffer statBuffer(sizeof(Statistics), Storage);

        Model model{ std::vector<uint32_t>(entries), std::vector<uint32_t>(entries),
            std::vector<PageRecord>(PoolPages) };
        std::memcpy(pageBuffer.as<PageRecord>(), model.pages.data(),
            sizeof(PageRecord) * PoolPages);

        HeadlessComputeKernel age(*gpu, Iridium::Test::shaderBinary("vsm_age_comp.spv"));
        HeadlessComputeKernel finalize(*gpu, Iridium::Test::shaderBinary("vsm_finalize_comp.spv"));
        HeadlessComputeKernel requests(*gpu, Iridium::Test::shaderBinary("vsm_requests_comp.spv"));
        HeadlessComputeKernel allocate(*gpu, Iridium::Test::shaderBinary("vsm_allocate_comp.spv"));
        HeadlessComputeKernel dirty(*gpu, Iridium::Test::shaderBinary("vsm_dirty_comp.spv"));
        HeadlessComputeKernel publish(*gpu, Iridium::Test::shaderBinary("vsm_publish_comp.spv"));
        HeadlessComputeKernel propagate(*gpu, Iridium::Test::shaderBinary("vsm_propagate_comp.spv"));
        const std::map<std::pair<uint32_t, uint32_t>, VkBuffer> bindings{
            { { 0, 0 }, frameBuffer.value.buffer }, { { 0, 1 }, slotBuffer.value.buffer },
            { { 0, 2 }, tableBuffer.value.buffer }, { { 0, 3 }, stampBuffer.value.buffer },
            { { 0, 4 }, pageBuffer.value.buffer }, { { 0, 5 }, workBuffer.value.buffer },
            { { 0, 6 }, statBuffer.value.buffer } };

        PushWork work{};
        std::memcpy(work.layout.data(), &layout, sizeof(work.layout));

        std::mt19937 random(0x4d372e38u);
        uint32_t pendingAfter = 0, carriedPending = 0;
        uint64_t totalAllocated = 0, totalEvicted = 0, totalFailed = 0, totalOverBudget = 0,
            totalReleased = 0;
        for (uint32_t frameIndex = 1; frameIndex <= FrameCount; ++frameIndex) {
            // A camera that scrolls three level-0 pages a frame in X and one in Y,
            // through negative coordinates; level i's window follows at 1 / 2^i.
            const int32_t cameraX = static_cast<int32_t>(frameIndex) * 3 - 70;
            const int32_t cameraY = 40 - static_cast<int32_t>(frameIndex);
            std::array<SlotRecord, SlotCount> slots{};
            for (uint32_t level = 0; level < Levels; ++level) {
                SlotRecord& slot = slots[FirstSlot + level];
                slot.originPageX = (cameraX >> level) - static_cast<int32_t>(PagesPerAxis / 2);
                slot.originPageY = (cameraY >> level) - static_cast<int32_t>(PagesPerAxis / 2);
                slot.flags = SlotActive | SlotDirectional;
                slot.level = level;
                slot.worldUnitsPerTexel = 0.001f * static_cast<float>(1u << level);
            }
            if (frameIndex == 20) slots[FirstSlot + 1].flags |= SlotReset;

            FrameHeader frame{};
            frame.frame = frameIndex;
            frame.slotCount = SlotCount;
            frame.poolPages = PoolPages;
            frame.rasterBudgetPages = frameIndex >= 12 && frameIndex <= 14 ? 50u : 4'096u;
            frame.directionalFirstSlot = FirstSlot;
            frame.directionalLevelCount = Levels;

            // Requests: cells near each window's centre (so pages repeat across
            // frames), a third of them fallback requests. Frame 10 and 30 ask for
            // more than the pool holds.
            const uint32_t requestCount = frameIndex == 10 || frameIndex == 30 ? 2'600u
                : 240u + frameIndex * 7u;
            const int32_t spread = frameIndex == 10 || frameIndex == 30 ? 60 : 14;
            std::uniform_int_distribution<int32_t> offset(-spread, spread - 1);
            std::uniform_int_distribution<uint32_t> levelChoice(0, Levels - 1);
            std::uniform_int_distribution<uint32_t> third(0, 2);
            for (uint32_t index = 0; index < requestCount; ++index) {
                const uint32_t level = levelChoice(random);
                const SlotRecord& slot = slots[FirstSlot + level];
                const int32_t pageX = slot.originPageX + 64 + offset(random);
                const int32_t pageY = slot.originPageY + 64 + offset(random);
                uint32_t& stamp = model.stamps[(FirstSlot + level) * EntriesPerSlot +
                    toroidalPageIndex(pageX, pageY)];
                stamp = (std::max)(stamp, requestStamp(frameIndex, third(random) == 0));
            }

            std::memcpy(frameBuffer.as<FrameHeader>(), &frame, sizeof(frame));
            std::memcpy(slotBuffer.as<SlotRecord>(), slots.data(), sizeof(slots));
            std::memcpy(stampBuffer.as<uint32_t>(), model.stamps.data(),
                entries * sizeof(uint32_t));
            uint32_t* words = workBuffer.as<uint32_t>();
            std::fill_n(words, HeaderWords, 0u);
            std::fill_n(words + layout.pageCounts, layout.pageBlocks * PageClasses, 0u);
            std::fill_n(words + layout.requestCounts, layout.requestBlocks * RequestClasses, 0u);
            std::fill_n(words + layout.dirtyCounts, layout.pageBlocks * RequestClasses, 0u);
            std::memset(statBuffer.as<Statistics>(), 0, sizeof(Statistics));

            work.mode = 0;
            age.dispatch(bindings, bytesOf(work), layout.pageBlocks);
            finalize.dispatch(bindings, bytesOf(PushFinalize{ layout.pageCounts,
                layout.pageBlocks, PageClasses, HeaderAvailable }), 1);
            work.mode = 1;
            age.dispatch(bindings, bytesOf(work), layout.pageBlocks);
            const uint32_t scanBlocks = Levels * layout.scanBlocksPerSlot;
            work.mode = 0;
            requests.dispatch(bindings, bytesOf(work), scanBlocks);
            finalize.dispatch(bindings, bytesOf(PushFinalize{ layout.requestCounts,
                scanBlocks, RequestClasses, HeaderRequests }), 1);
            work.mode = 1;
            requests.dispatch(bindings, bytesOf(work), scanBlocks);
            const uint32_t requestGroups = (layout.requestCapacity + 63u) / 64u;
            allocate.dispatch(bindings, bytesOf(work), requestGroups);
            work.mode = 0;
            dirty.dispatch(bindings, bytesOf(work), layout.pageBlocks);
            finalize.dispatch(bindings, bytesOf(PushFinalize{ layout.dirtyCounts,
                layout.pageBlocks, RequestClasses, HeaderDirty }), 1);
            work.mode = 1;
            dirty.dispatch(bindings, bytesOf(work), layout.pageBlocks);
            work.mode = 2;
            dirty.dispatch(bindings, bytesOf(work), 1);
            publish.dispatch(bindings, bytesOf(work), (PoolPages + 63u) / 64u);
            for (uint32_t level = Levels; level-- > 0;)
                propagate.dispatch(bindings, bytesOf(level),
                    PagesPerAxis * PagesPerAxis / 64u);

            const Statistics expected = step(model, frame, slots, layout);
            const Statistics actual = *statBuffer.as<Statistics>();
            IRIDIUM_CHECK_MSG(actual.requested == expected.requested &&
                actual.resident == expected.resident && actual.allocated == expected.allocated &&
                actual.evicted == expected.evicted && actual.released == expected.released &&
                actual.published == expected.published &&
                actual.overBudget == expected.overBudget && actual.failed == expected.failed &&
                actual.fallbackRequested == expected.fallbackRequested,
                "statistics, frame " << frameIndex << ": allocated " << actual.allocated
                    << '/' << expected.allocated << " evicted " << actual.evicted << '/'
                    << expected.evicted << " failed " << actual.failed << '/'
                    << expected.failed << " released " << actual.released << '/'
                    << expected.released);
            IRIDIUM_CHECK_MSG(std::memcmp(tableBuffer.as<uint32_t>(), model.table.data(),
                entries * sizeof(uint32_t)) == 0, "page table, frame " << frameIndex);
            pendingAfter = 0;
            for (const uint32_t value : model.table) pendingAfter += (value & EntryPending) != 0;
            carriedPending = (std::max)(carriedPending, pendingAfter);
            IRIDIUM_CHECK_MSG(std::memcmp(pageBuffer.as<PageRecord>(), model.pages.data(),
                sizeof(PageRecord) * PoolPages) == 0, "page records, frame " << frameIndex);
            totalAllocated += expected.allocated;
            totalEvicted += expected.evicted;
            totalFailed += expected.failed;
            totalOverBudget += expected.overBudget;
            totalReleased += expected.released;
        }
        // The sequence must have exercised every path it is there for.
        IRIDIUM_CHECK(totalAllocated > 4'000 && totalEvicted > 500 && totalFailed > 500 &&
            totalOverBudget > 100 && totalReleased > 100);
        // The small budget left pages pending across frames, and they were drawn later.
        IRIDIUM_CHECK(carriedPending > 100);

        // Invariants of the final state: every owned page and its entry point at each
        // other, and no entry is both pending and sampleable.
        uint32_t owned = 0;
        for (uint32_t page = 0; page < PoolPages; ++page) {
            const PageRecord& record = model.pages[page];
            if (record.entry == FreePageEntry) continue;
            ++owned;
            const uint32_t value = model.table[record.entry];
            IRIDIUM_CHECK((value & EntryAllocated) != 0 && (value & EntryPhysicalMask) == page);
        }
        uint32_t allocated = 0;
        for (const uint32_t value : model.table) {
            if ((value & EntryAllocated) != 0) ++allocated;
            IRIDIUM_CHECK((value & (EntryPending | EntrySampleable)) !=
                (EntryPending | EntrySampleable));
        }
        IRIDIUM_CHECK(owned == allocated);
        std::cout << "  frames " << FrameCount << ", allocated " << totalAllocated
            << ", evicted " << totalEvicted << ", failed " << totalFailed
            << ", over budget " << totalOverBudget << ", released " << totalReleased << '\n';
        return gpu->validationErrors() == 0u;
    }

    // Static checks of the shared layout.
    bool testLayout() {
        IRIDIUM_CHECK(mipEntryOffset(1) == 16'384 && mipEntryOffset(7) == 21'844);
        IRIDIUM_CHECK(toroidalPageIndex(0, 0) == 0 && toroidalPageIndex(-1, -1) == 127 * 128 + 127);
        IRIDIUM_CHECK(toroidalPageIndex(128, 129) == 128);
        IRIDIUM_CHECK(clipLevelForDistance(3.0) == 0 && clipLevelForDistance(5.0) == 1);
        IRIDIUM_CHECK(clipLevelForDistance(1.0e9) == MaxClipLevels - 1);
        const WorkLayout layout = buildWorkLayout(8'192, 16, DirectionalBlocksPerSlot);
        IRIDIUM_CHECK(layout.pageBlocks == 8 && layout.requestBlocks == 256);
        IRIDIUM_CHECK(layout.pageClass == HeaderWords && layout.pageCounts == HeaderWords + 8'192);
        IRIDIUM_CHECK(layout.totalWords == HeaderWords + 8'192 + 8 * PageClasses + 8'192 +
            256 * RequestClasses + 8'192 + 8 * RequestClasses + 8'192);
        IRIDIUM_CHECK(requestStamp(5, true) > requestStamp(5, false) &&
            requestStamp(6, false) > requestStamp(5, true));
        return true;
    }

} // namespace

int main() {
    try {
        gpu = std::make_unique<HeadlessVulkanDevice>(
            HeadlessVulkanDevice::Options{ "Iridium virtual shadow residency" });
    } catch (const std::exception& exception) {
        std::cerr << "headless Vulkan device unavailable: " << exception.what() << '\n';
        return 1;
    }
    constexpr Iridium::Test::TestCase tests[] = {
        { "Virtual shadow page layout", testLayout },
        { "Residency passes match the serial model", testResidencyMatchesModel },
    };
    const int result = Iridium::Test::runTests(tests);
    gpu.reset();
    return result;
}
