#include "assets/model/ClusterPageStreamer.h"

#include "renderer/rhi/IRenderBackend.h"

#include <algorithm>
#include <span>

namespace Iridium {

    namespace {
        // Pool offset 0 means "not resident", so nothing is placed there.
        constexpr uint64_t kPoolStart = GeometryClusterPageAlignment;
        constexpr uint64_t kSlotBytes = kModelClusterPageBytes;
        constexpr uint32_t kNoPrimitive = 0xffffffffu;
    }

    // Reads, checks, decodes and builds one page. Caller-owned and reused, so
    // a steady stream of loads allocates nothing once the storage has grown.
    class ClusterPageStreamer::LoadJob final : public Tasks::TaskSet {
    public:
        LoadJob() noexcept
            : TaskSet(Tasks::TaskPriority::Background, 1, 1, "asset.cluster_page.load") {}
        void runInline() { run(); }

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
                    // A ranged read of the child artifact.
                    if (!readModelClusterPageBytes(source->path, source->payloadOffset,
                            source->index, page, coded_)) {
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
    };

    ClusterPageStreamer::ClusterPageStreamer() = default;
    ClusterPageStreamer::~ClusterPageStreamer() { shutdown(); }

    bool ClusterPageStreamer::create(IRenderBackend& backend, Tasks::TaskSystem* tasks,
        const Settings& settings) {
        shutdown();
        if (settings.poolBytes < kPoolStart + 2u * kSlotBytes || settings.maxPages == 0 ||
            !backend.createClusterPagePool(settings.poolBytes, settings.maxPages)) {
            return false;
        }
        backend_ = &backend;
        tasks_ = tasks;
        settings_ = settings;
        statistics_ = {};
        statistics_.poolBytes = settings.poolBytes;
        tablePrimitive_.assign(settings.maxPages, kNoPrimitive);
        for (uint32_t index = 0; index < (std::max)(settings.loadJobs, 1u); ++index)
            jobs_.push_back(std::make_unique<LoadJob>());
        candidates_.reserve(4096);
        uploading_.reserve(1024);
        pendingFrees_.reserve(1024);
        freeSlots_.reserve(static_cast<size_t>(settings.poolBytes / kSlotBytes) + 1u);
        slotEnd_ = kPoolStart;
        rootBegin_ = settings.poolBytes & ~uint64_t{ GeometryClusterPageAlignment - 1u };
        return true;
    }

    void ClusterPageStreamer::shutdown() noexcept {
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

    bool ClusterPageStreamer::evictOne() {
        // The resident page unused longest, with nothing finer depending on
        // it. A page used recently stays: the view still needs it.
        Primitive* bestPrimitive = nullptr;
        uint32_t bestPage = 0;
        uint32_t bestUsed = tick_;
        for (Primitive& primitive : primitives_) {
            if (primitive.table == GeometryClusterNoPageTable) continue;
            for (uint32_t page = 0; page < primitive.pages.size(); ++page) {
                const Page& state = primitive.pages[page];
                if (state.state != PageState::Resident || state.root || state.pins != 0 ||
                    state.lastUsed + settings_.keepTicks >= tick_ ||
                    state.lastUsed >= bestUsed) {
                    continue;
                }
                bestPrimitive = &primitive;
                bestPage = page;
                bestUsed = state.lastUsed;
            }
        }
        if (bestPrimitive == nullptr) return false;
        const uint64_t offset = uint64_t{ bestPrimitive->pages[bestPage].offsetUnits } *
            GeometryClusterPageAlignment;
        backend_->setClusterPage(bestPrimitive->table, bestPage, 0u);
        setAbsent(*bestPrimitive, bestPage);
        release(offset, 0u);
        ++statistics_.evictions;
        return true;
    }

    bool ClusterPageStreamer::takeSlot(uint64_t& offset) {
        if (freeSlots_.empty() && slotEnd_ + kSlotBytes > rootBegin_) {
            // An eviction frees a slot only once its frames have retired;
            // this request finds one on a later tick.
            (void)evictOne();
            return false;
        }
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

    void ClusterPageStreamer::tick() {
        if (!active()) return;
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
            if (uploaded != 0 && uploaded + job->bytes.size() > settings_.uploadBytesPerTick)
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
            backend_->beginDeferredUploads();
            backend_->uploadClusterPoolBytes(offset, job->bytes);
            page.ticket = backend_->endDeferredUploads();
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
    }

} // namespace Iridium
