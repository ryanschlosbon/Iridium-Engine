#include "assets/model/ClusterPageStreamer.h"

#include "renderer/rhi/IRenderBackend.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>

namespace Iridium {

    namespace {
        constexpr uint64_t kSlotBytes = kModelClusterPageBytes;
        static_assert(kSlotBytes == GeometryClusterPoolSlotBytes);
        constexpr uint64_t kDirectoryEntry = sizeof(GeometryClusterPoolHeader);
        // Root pages the pool's directory can name (the debug views' lookup).
        constexpr uint64_t kMinRootEntries = 1024;
        constexpr uint64_t kMaxRootEntries = 32768;
        constexpr uint32_t kNoPrimitive = 0xffffffffu;
    }

    // Reads, checks, decodes and builds one page. Caller-owned and reused, so
    // a steady stream of loads allocates nothing once the storage has grown.
    class ClusterPageStreamer::LoadJob final : public Tasks::TaskSet {
    public:
        LoadJob() noexcept
            : TaskSet(Tasks::TaskPriority::Background, 1, 1, "asset.cluster_page.load") {}
        void runInline() { run(); }
        // Room for the largest page, so loading never grows the storage.
        void reserve() {
            bytes.reserve(kSlotBytes);
            coded_.reserve(kSlotBytes);
            data_.clusters.reserve(kSlotBytes / sizeof(GeometryClusterVertex));
            data_.vertices.reserve(kSlotBytes / sizeof(GeometryClusterVertex));
            data_.localIndices.reserve(kSlotBytes);
            data_.scratch.reserve(2u * kSlotBytes);
        }

        bool busy = false;
        uint32_t primitive = 0;
        uint32_t generation = 0;
        uint32_t page = 0;
        std::shared_ptr<const ModelClusterStreamSource> source;
        std::vector<std::byte> bytes;
        bool ok = false;
        // Ticks it has waited for a pool slot.
        uint32_t waited = 0;

    private:
        void execute(Tasks::TaskRange, uint32_t) override { run(); }
        void run() noexcept {
            ok = false;
            try {
                const ModelClusterPageLocation& location = source->index.locations[page];
                std::span<const std::byte> coded;
                if (!source->path.empty()) {
                    // A ranged read of the child artifact, through a file
                    // the job keeps open while it serves the same model.
                    if (!file_.is_open() || filePath_ != source->path) {
                        file_.close();
                        file_.clear();
                        file_.open(source->path, std::ios::binary);
                        filePath_ = source->path;
                    }
                    if (!readModelClusterPageBytes(file_, source->payloadOffset,
                            source->index, page, coded_)) {
                        file_.close();
                        return;
                    }
                    coded = coded_;
                } else {
                    coded = std::span(source->section).subspan(
                        static_cast<size_t>(source->index.codedOffset) + location.offset,
                        location.size);
                }
                if (!decodeModelClusterPage(source->index, page, coded, data_)) return;
                buildGeometryClusterPage(*source, page, data_, bytes);
                ok = true;
            } catch (...) {
            }
        }
        ModelClusterPageData data_;
        std::vector<std::byte> coded_;
        std::ifstream file_;
        std::filesystem::path filePath_;
    };

    ClusterPageStreamer::ClusterPageStreamer() = default;
    ClusterPageStreamer::~ClusterPageStreamer() { shutdown(); }

    bool ClusterPageStreamer::create(IRenderBackend& backend, Tasks::TaskSystem* tasks,
        const Settings& settings) {
        shutdown();
        // The pool begins with its directory (GeometryClusterPoolHeader), which
        // also keeps offset 0 ("not resident") free of pages.
        const uint64_t slotCount = settings.poolBytes / kSlotBytes;
        const uint64_t rootCapacity = std::clamp(settings.poolBytes / 65536u,
            kMinRootEntries, kMaxRootEntries);
        const uint64_t poolStart = kDirectoryEntry * (1u + slotCount + rootCapacity);
        if (settings.poolBytes < poolStart + 2u * kSlotBytes || settings.maxPages == 0 ||
            !backend.createClusterPagePool(settings.poolBytes, settings.maxPages)) {
            return false;
        }
        poolStart_ = poolStart;
        slotCount_ = static_cast<uint32_t>(slotCount);
        rootDirectory_.clear();
        rootDirectory_.reserve(static_cast<size_t>(rootCapacity));
        rootDirectoryDirty_ = true;
        backend_ = &backend;
        tasks_ = tasks;
        settings_ = settings;
        statistics_ = {};
        statistics_.poolBytes = settings.poolBytes;
        tablePrimitive_.assign(settings.maxPages, kNoPrimitive);
        for (uint32_t index = 0; index < (std::max)(settings.loadJobs, 1u); ++index) {
            jobs_.push_back(std::make_unique<LoadJob>());
            jobs_.back()->reserve();
        }
        candidates_.reserve(4096);
        uploading_.reserve(1024);
        pendingFrees_.reserve(1024);
        freeSlots_.reserve(static_cast<size_t>(settings.poolBytes / kSlotBytes) + 1u);
        slotEnd_ = poolStart_;
        rootBegin_ = settings.poolBytes & ~uint64_t{ GeometryClusterPageAlignment - 1u };
        return true;
    }

    void ClusterPageStreamer::shutdown() noexcept {
        if (backend_ != nullptr && statistics_.ticks != 0) {
            // One line per run: what the pool held and whether it kept up.
            std::cout << "Cluster page streaming: pool " << (statistics_.poolBytes >> 20u) <<
                " MiB, " << statistics_.residentPages << " of " << statistics_.pages <<
                " pages resident (" << (statistics_.residentBytes >> 20u) << " MiB, roots " <<
                (statistics_.rootBytes >> 20u) << " MiB), wanted at the end " <<
                statistics_.wantedPages << ", installs " << statistics_.installs <<
                ", evictions " << statistics_.evictions << ", starved " <<
                statistics_.starved << ", failed loads " << statistics_.failedLoads <<
                std::endl;
        }
        for (const std::unique_ptr<LoadJob>& job : jobs_) {
            if (job->busy && tasks_ != nullptr) tasks_->wait(*job);
        }
        jobs_.clear();
        primitives_.clear();
        tablePrimitive_.clear();
        candidates_.clear();
        uploading_.clear();
        pendingFrees_.clear();
        freeSlots_.clear();
        freeRoots_.clear();
        rootDirectory_.clear();
        backend_ = nullptr;
        tasks_ = nullptr;
    }

    bool ClusterPageStreamer::parentsResident(const Primitive& primitive,
        uint32_t page) const noexcept {
        const ModelClusterIndex& index = primitive.source->index;
        for (uint32_t item = index.parentOffsets[page];
                item < index.parentOffsets[page + 1u]; ++item) {
            if (primitive.pages[index.parents[item]].state != PageState::Resident) return false;
        }
        return true;
    }

    bool ClusterPageStreamer::parentsPresent(const Primitive& primitive,
        uint32_t page) const noexcept {
        const ModelClusterIndex& index = primitive.source->index;
        for (uint32_t item = index.parentOffsets[page];
                item < index.parentOffsets[page + 1u]; ++item) {
            if (primitive.pages[index.parents[item]].state == PageState::Absent) return false;
        }
        return true;
    }

    void ClusterPageStreamer::pinParents(Primitive& primitive, uint32_t page,
        int delta) noexcept {
        const ModelClusterIndex& index = primitive.source->index;
        for (uint32_t item = index.parentOffsets[page];
                item < index.parentOffsets[page + 1u]; ++item) {
            primitive.pages[index.parents[item]].pins += static_cast<uint32_t>(delta);
        }
    }

    void ClusterPageStreamer::setAbsent(Primitive& primitive, uint32_t page) noexcept {
        Page& state = primitive.pages[page];
        if (state.state == PageState::Absent) return;
        if (state.state == PageState::Resident) {
            --statistics_.residentPages;
            statistics_.residentBytes -= state.bytes;
        }
        state.state = PageState::Absent;
        state.offsetUnits = 0;
        pinParents(primitive, page, -1);
    }

    void ClusterPageStreamer::release(uint64_t offset, uint64_t rootBytes) {
        // The range may still be read by frames up to the one being built.
        pendingFrees_.push_back({ frameSerial_, offset, rootBytes });
    }

    bool ClusterPageStreamer::takeRootRange(uint64_t bytes, uint64_t& offset) {
        for (size_t index = 0; index < freeRoots_.size(); ++index) {
            if (freeRoots_[index].bytes < bytes) continue;
            offset = freeRoots_[index].offset;
            freeRoots_[index].offset += bytes;
            freeRoots_[index].bytes -= bytes;
            if (freeRoots_[index].bytes == 0)
                freeRoots_.erase(freeRoots_.begin() + static_cast<ptrdiff_t>(index));
            return true;
        }
        if (rootBegin_ < slotEnd_ + bytes) return false;
        rootBegin_ -= bytes;
        offset = rootBegin_;
        return true;
    }

    void ClusterPageStreamer::evict(uint32_t count) {
        // The resident pages unused longest, with nothing finer depending on
        // them, found in one pass. A page used recently stays: the view still
        // needs it.
        struct Victim { Primitive* primitive; uint32_t page; uint32_t used; };
        std::array<Victim, 16> victims{};
        count = (std::min)(count, static_cast<uint32_t>(victims.size()));
        uint32_t found = 0;
        for (Primitive& primitive : primitives_) {
            if (primitive.table == GeometryClusterNoPageTable) continue;
            for (uint32_t page = 0; page < primitive.pages.size(); ++page) {
                const Page& state = primitive.pages[page];
                if (state.state != PageState::Resident || state.root || state.pins != 0 ||
                    state.lastUsed + settings_.keepTicks >= tick_) {
                    continue;
                }
                if (found == count && state.lastUsed >= victims[found - 1u].used) continue;
                // Kept sorted, oldest first.
                uint32_t place = found < count ? found++ : count - 1u;
                while (place > 0 && victims[place - 1u].used > state.lastUsed) {
                    victims[place] = victims[place - 1u];
                    --place;
                }
                victims[place] = { &primitive, page, state.lastUsed };
            }
        }
        for (uint32_t index = 0; index < found; ++index) {
            Primitive& primitive = *victims[index].primitive;
            const uint32_t page = victims[index].page;
            // Evicting a page may have unpinned an earlier victim's parent,
            // never pinned one: every victim is still evictable.
            const uint64_t offset = uint64_t{ primitive.pages[page].offsetUnits } *
                GeometryClusterPageAlignment;
            backend_->setClusterPage(primitive.table, page, 0u);
            setAbsent(primitive, page);
            release(offset, 0u);
            ++statistics_.evictions;
        }
    }

    bool ClusterPageStreamer::takeSlot(uint64_t& offset) {
        if (freeSlots_.empty() && slotEnd_ + kSlotBytes > rootBegin_) return false;
        if (!freeSlots_.empty()) {
            offset = freeSlots_.back();
            freeSlots_.pop_back();
            return true;
        }
        offset = slotEnd_;
        slotEnd_ += kSlotBytes;
        return true;
    }

    uint32_t ClusterPageStreamer::add(std::shared_ptr<const ModelClusterStreamSource> source) {
        if (!active() || !source || source->index.pages.empty())
            return GeometryClusterNoPageTable;
        const ModelClusterIndex& index = source->index;
        // The root page, decoded here: it must be drawable from the first frame.
        LoadJob root;
        root.source = source;
        root.page = 0;
        root.runInline();
        uint64_t offset = 0;
        if (!root.ok || !takeRootRange(root.bytes.size(), offset))
            return GeometryClusterNoPageTable;
        std::vector<uint32_t> firstClusters(index.pages.size());
        for (size_t page = 0; page < index.pages.size(); ++page)
            firstClusters[page] = index.pages[page].firstCluster;
        const uint32_t table = backend_->registerClusterPageTable(firstClusters);
        if (table == GeometryClusterNoPageTable) {
            freeRoots_.push_back({ 0u, offset, root.bytes.size() });
            return GeometryClusterNoPageTable;
        }
        backend_->uploadClusterPoolBytes(offset, root.bytes);
        backend_->setClusterPage(table, 0u,
            static_cast<uint32_t>(offset / GeometryClusterPageAlignment));

        uint32_t slot = 0;
        while (slot < primitives_.size() &&
                primitives_[slot].table != GeometryClusterNoPageTable) {
            ++slot;
        }
        if (slot == primitives_.size()) primitives_.emplace_back();
        Primitive& primitive = primitives_[slot];
        primitive.source = std::move(source);
        primitive.table = table;
        ++primitive.generation;
        primitive.pages.assign(index.pages.size(), {});
        Page& rootPage = primitive.pages[0];
        rootPage.state = PageState::Resident;
        rootPage.root = true;
        rootPage.offsetUnits = static_cast<uint32_t>(offset / GeometryClusterPageAlignment);
        rootPage.bytes = static_cast<uint32_t>(root.bytes.size());
        rootPage.lastUsed = tick_;
        if (rootDirectory_.size() < rootDirectory_.capacity()) {
            const GeometryClusterPoolRoot entry{ rootPage.offsetUnits,
                rootPage.offsetUnits + static_cast<uint32_t>(
                    (root.bytes.size() + GeometryClusterPageAlignment - 1u) /
                    GeometryClusterPageAlignment),
                index.pages[0].clusterCount, 0u };
            rootDirectory_.insert(std::ranges::lower_bound(rootDirectory_, entry.start, {},
                &GeometryClusterPoolRoot::start), entry);
            rootDirectoryDirty_ = true;
        }
        tablePrimitive_[table] = slot;
        ++statistics_.primitives;
        statistics_.pages += static_cast<uint32_t>(index.pages.size());
        ++statistics_.residentPages;
        statistics_.residentBytes += rootPage.bytes;
        statistics_.rootBytes += rootPage.bytes;
        statistics_.peakResidentPages =
            (std::max)(statistics_.peakResidentPages, statistics_.residentPages);
        return table;
    }

    void ClusterPageStreamer::remove(uint32_t table) noexcept {
        if (!active() || table >= tablePrimitive_.size() ||
            tablePrimitive_[table] == kNoPrimitive) {
            return;
        }
        Primitive& primitive = primitives_[tablePrimitive_[table]];
        const GeometryClusterPagePoolState state = backend_->clusterPagePoolState();
        frameSerial_ = state.frameSerial;
        for (uint32_t page = 0; page < primitive.pages.size(); ++page) {
            const Page& entry = primitive.pages[page];
            if (entry.state == PageState::Resident || entry.state == PageState::Uploading) {
                release(uint64_t{ entry.offsetUnits } * GeometryClusterPageAlignment,
                    entry.root ? entry.bytes : 0u);
            }
            if (entry.state == PageState::Resident) {
                --statistics_.residentPages;
                statistics_.residentBytes -= entry.bytes;
                if (entry.root) statistics_.rootBytes -= entry.bytes;
            }
            if (entry.root) {
                const auto found = std::ranges::lower_bound(rootDirectory_,
                    entry.offsetUnits, {}, &GeometryClusterPoolRoot::start);
                if (found != rootDirectory_.end() && found->start == entry.offsetUnits) {
                    rootDirectory_.erase(found);
                    rootDirectoryDirty_ = true;
                }
            }
        }
        std::erase_if(uploading_, [&](const Candidate& item) {
            return item.primitive == tablePrimitive_[table];
        });
        backend_->releaseClusterPageTable(table);
        --statistics_.primitives;
        statistics_.pages -= static_cast<uint32_t>(primitive.pages.size());
        tablePrimitive_[table] = kNoPrimitive;
        primitive.table = GeometryClusterNoPageTable;
        primitive.pages.clear();
        primitive.source.reset();
        // Jobs still loading its pages find a new generation and are dropped.
        ++primitive.generation;
    }

    void ClusterPageStreamer::want(uint32_t primitiveIndex, uint32_t page, float priority) {
        Primitive& primitive = primitives_[primitiveIndex];
        // A page is loaded only under resident parents: an absent parent is
        // wanted first (parents are earlier pages, so this ends at the root).
        const ModelClusterIndex& index = primitive.source->index;
        for (;;) {
            Page& state = primitive.pages[page];
            if (state.state != PageState::Absent) return;
            uint32_t missing = GeometryClusterNoPage;
            for (uint32_t item = index.parentOffsets[page];
                    item < index.parentOffsets[page + 1u]; ++item) {
                // A parent that is resident or on its way is enough to start
                // loading: the page is published only after its parents.
                if (primitive.pages[index.parents[item]].state != PageState::Absent) continue;
                missing = index.parents[item];
                break;
            }
            if (missing == GeometryClusterNoPage) break;
            page = missing;
        }
        Page& state = primitive.pages[page];
        if (state.wantedTick == tick_) {
            state.priority = (std::max)(state.priority, priority);
            return;
        }
        state.wantedTick = tick_;
        state.priority = priority;
        if (candidates_.size() < candidates_.capacity())
            candidates_.push_back({ primitiveIndex, page, priority });
    }

    uint64_t ClusterPageStreamer::tick(uint64_t uploadBudgetBytes) {
        if (!active()) return 0;
        uploadBudgetBytes = (std::min)(uploadBudgetBytes, settings_.uploadBytesPerTick);
        ++tick_;
        ++statistics_.ticks;
        const GeometryClusterPagePoolState pool = backend_->clusterPagePoolState();
        completedSerial_ = pool.completedSerial;
        frameSerial_ = pool.frameSerial;

        // Ranges no frame can read any more are free again.
        std::erase_if(pendingFrees_, [&](const PendingFree& item) {
            if (item.serial > completedSerial_) return false;
            if (item.bytes == 0) freeSlots_.push_back(item.offset);
            else freeRoots_.push_back(item);
            return true;
        });

        if (rootDirectoryDirty_) {
            // The directory's root entries, then the header that counts them.
            rootDirectoryDirty_ = false;
            if (!rootDirectory_.empty()) {
                backend_->uploadClusterPoolBytes(kDirectoryEntry * (1u + slotCount_),
                    std::as_bytes(std::span(rootDirectory_)));
            }
            const GeometryClusterPoolHeader header{ GeometryClusterPoolMagic, slotCount_,
                static_cast<uint32_t>(poolStart_ / GeometryClusterPageAlignment),
                static_cast<uint32_t>(rootDirectory_.size()) };
            backend_->uploadClusterPoolBytes(0u, std::as_bytes(std::span(&header, 1)));
        }

        // What the last retired frame used and wanted.
        candidates_.clear();
        const std::span<const GeometryClusterPageRequest> requests =
            backend_->clusterPageRequests();
        for (const GeometryClusterPageRequest& request : requests) {
            if (request.table >= tablePrimitive_.size() ||
                tablePrimitive_[request.table] == kNoPrimitive) {
                continue;
            }
            const uint32_t primitiveIndex = tablePrimitive_[request.table];
            Primitive& primitive = primitives_[primitiveIndex];
            if (request.page >= primitive.pages.size()) continue;
            Page& page = primitive.pages[request.page];
            if (page.state == PageState::Resident) {
                page.lastUsed = tick_;
            } else if (page.state == PageState::Absent) {
                ++statistics_.requests;
                want(primitiveIndex, request.page, request.priority);
            }
        }

        // Publish the pages whose uploads have become visible.
        for (size_t item = 0; item < uploading_.size();) {
            Primitive& primitive = primitives_[uploading_[item].primitive];
            Page& page = primitive.pages[uploading_[item].page];
            if (!parentsPresent(primitive, uploading_[item].page)) {
                // A parent failed to load: this page cannot be published.
                release(uint64_t{ page.offsetUnits } * GeometryClusterPageAlignment, 0u);
                setAbsent(primitive, uploading_[item].page);
                uploading_[item] = uploading_.back();
                uploading_.pop_back();
                continue;
            }
            // Published only once its upload is visible and after its parents.
            if (!backend_->deferredUploadsVisible(page.ticket) ||
                !parentsResident(primitive, uploading_[item].page)) {
                ++item;
                continue;
            }
            backend_->setClusterPage(primitive.table, uploading_[item].page,
                page.offsetUnits);
            page.state = PageState::Resident;
            page.lastUsed = tick_;
            ++statistics_.residentPages;
            statistics_.residentBytes += page.bytes;
            statistics_.peakResidentPages =
                (std::max)(statistics_.peakResidentPages, statistics_.residentPages);
            uploading_[item] = uploading_.back();
            uploading_.pop_back();
        }

        // Loaded pages go into pool slots, within the tick's upload budget.
        uint64_t uploaded = 0;
        uint32_t waiting = 0;
        const size_t firstUploaded = uploading_.size();
        for (const std::unique_ptr<LoadJob>& job : jobs_) {
            if (!job->busy || (tasks_ != nullptr && !job->isComplete())) continue;
            const bool live = job->primitive < primitives_.size() &&
                primitives_[job->primitive].generation == job->generation &&
                primitives_[job->primitive].table != GeometryClusterNoPageTable;
            if (!live) {
                job->busy = false;
                job->source.reset();
                continue;
            }
            Primitive& primitive = primitives_[job->primitive];
            Page& page = primitive.pages[job->page];
            if (!job->ok) {
                ++statistics_.failedLoads;
                setAbsent(primitive, job->page);
                job->busy = false;
                job->source.reset();
                continue;
            }
            if (uploaded != 0 && uploaded + job->bytes.size() > uploadBudgetBytes)
                continue;
            uint64_t offset = 0;
            if (!takeSlot(offset)) {
                // The pool is in use: give up after a while, so the job can
                // serve a page that matters more by then.
                if (++job->waited > settings_.keepTicks) {
                    ++statistics_.starved;
                    setAbsent(primitive, job->page);
                    job->busy = false;
                    job->source.reset();
                } else {
                    ++waiting;
                }
                continue;
            }
            // One deferred scope serves every page of the tick.
            if (uploaded == 0) backend_->beginDeferredUploads();
            backend_->uploadClusterPoolBytes(offset, job->bytes);
            const ModelClusterPage& layout = primitive.source->index.pages[job->page];
            const GeometryClusterPoolSlot slot{ job->page, layout.clusterCount,
                layout.firstCluster, 0u };
            backend_->uploadClusterPoolBytes(
                kDirectoryEntry * (1u + (offset - poolStart_) / kSlotBytes),
                std::as_bytes(std::span(&slot, 1)));
            page.state = PageState::Uploading;
            page.offsetUnits = static_cast<uint32_t>(offset / GeometryClusterPageAlignment);
            page.bytes = static_cast<uint32_t>(job->bytes.size());
            uploading_.push_back({ job->primitive, job->page, page.priority });
            uploaded += job->bytes.size();
            ++statistics_.installs;
            statistics_.installedBytes += job->bytes.size();
            job->busy = false;
            job->source.reset();
        }

        if (uploaded != 0) {
            const uint64_t ticket = backend_->endDeferredUploads();
            for (size_t item = firstUploaded; item < uploading_.size(); ++item)
                primitives_[uploading_[item].primitive].pages[uploading_[item].page].ticket = ticket;
        }
        // Loaded pages are waiting for slots: evict that many. An eviction
        // frees its slot only once its frames have retired, so they find
        // one on a later tick.
        if (waiting != 0) evict(waiting);
        statistics_.wantedPages = static_cast<uint32_t>(candidates_.size());
        statistics_.lastUploadBytes = uploaded;

        // Start loading the most wanted pages.
        std::ranges::sort(candidates_, [](const Candidate& a, const Candidate& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            return a.primitive != b.primitive ? a.primitive < b.primitive : a.page < b.page;
        });
        size_t next = 0;
        for (const std::unique_ptr<LoadJob>& job : jobs_) {
            // While loaded pages wait for slots the pool is full: loading
            // more would only decode pages that cannot be placed.
            if (waiting != 0) break;
            if (job->busy) continue;
            while (next < candidates_.size()) {
                const Candidate& candidate = candidates_[next];
                Primitive& primitive = primitives_[candidate.primitive];
                if (primitive.pages[candidate.page].state == PageState::Absent &&
                    parentsPresent(primitive, candidate.page)) {
                    break;
                }
                ++next;
            }
            if (next == candidates_.size()) break;
            const Candidate candidate = candidates_[next++];
            Primitive& primitive = primitives_[candidate.primitive];
            Page& page = primitive.pages[candidate.page];
            page.state = PageState::Loading;
            page.priority = candidate.priority;
            pinParents(primitive, candidate.page, 1);
            job->busy = true;
            job->waited = 0;
            job->primitive = candidate.primitive;
            job->generation = primitive.generation;
            job->page = candidate.page;
            job->source = primitive.source;
            job->ok = false;
            if (tasks_ != nullptr) tasks_->submit(*job);
            else job->runInline();
        }
        return uploaded;
    }

} // namespace Iridium
