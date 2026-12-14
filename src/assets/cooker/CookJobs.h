#pragma once

// M7.9.2: the cook job runner. Runs job(index) for every index in
// [0, count) on the calling thread's task system at Background priority.
//
// The task system cuts a Background set into one contiguous range per slot
// it grants and holds those slots until the set finishes (ADR-0015 /
// R5b.2). Uneven jobs in contiguous ranges leave most workers idle while one
// range drains, so this runner submits lanes rather than jobs, and every lane
// pulls the next index from a shared counter. Uneven jobs then balance across
// all granted workers.
//
// Results must be written per index; the schedule never affects them.
// Without a task system on this thread the jobs run serially in index
// order. `job` must be safe to call concurrently for distinct indices and
// must not throw (capture failures per index).

#include "core/tasks/TaskSystem.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Iridium {

    template <class Job>
    void runCookJobs(size_t count, Job&& job, const char* scopeName = nullptr) {
        if (count == 0) return;
        Tasks::TaskSystem* const tasks = Tasks::TaskSystem::forCurrentThread();
        if (tasks == nullptr || count == 1) {
            for (size_t index = 0; index < count; ++index) job(index);
            return;
        }
        // A Background set runs as equal chunks, one per granted slot, and the
        // grant is only known at admission (a nested set may get fewer slots
        // than the limit). With many more lanes than slots the chunks come
        // out at one per granted slot whatever the grant; a lane past the
        // last index exits after one counter read.
        const size_t slotLimit = (std::max)(tasks->backgroundSlotLimit(), 1u);
        const uint32_t lanes = static_cast<uint32_t>(
            count <= slotLimit ? count : slotLimit * 64u);
        std::atomic_size_t next{ 0 };
        tasks->parallelFor(Tasks::TaskPriority::Background, lanes, 1,
            [&](Tasks::TaskRange range, uint32_t) {
                for (uint32_t lane = range.begin; lane < range.end; ++lane) {
                    for (size_t index = next.fetch_add(1, std::memory_order_relaxed);
                        index < count;
                        index = next.fetch_add(1, std::memory_order_relaxed)) {
                        job(index);
                    }
                }
            }, scopeName);
    }

    // M7.9.2d: runs body(first, last) over [0, count) in contiguous bands of
    // `grain` items (the last band may be shorter), as cook jobs. A cook job
    // may call this (background fork-join cannot deadlock, ADR-0015). Bands
    // must write disjoint outputs; the band split never affects results.
    template <class Body>
    void runCookBands(size_t count, size_t grain, Body&& body,
        const char* scopeName = nullptr) {
        if (count == 0) return;
        grain = (std::max<size_t>)(grain, 1);
        const size_t bands = (count + grain - 1) / grain;
        runCookJobs(bands, [&](size_t band) {
            const size_t first = band * grain;
            body(first, (std::min)(count, first + grain));
        }, scopeName);
    }

} // namespace Iridium
