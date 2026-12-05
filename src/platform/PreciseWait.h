#pragma once

#include <chrono>

namespace Iridium::Platform {

    // Blocks the calling thread until `deadline` with sub-millisecond accuracy:
    // a high-resolution OS wait for most of the interval, then a short yield
    // loop for the remainder. Returns immediately for a deadline in the past.
    class PreciseWait final {
    public:
        PreciseWait();
        ~PreciseWait();
        PreciseWait(const PreciseWait&) = delete;
        PreciseWait& operator=(const PreciseWait&) = delete;

        void until(std::chrono::steady_clock::time_point deadline);

    private:
        void* timer_ = nullptr; // Windows high-resolution waitable timer
    };

} // namespace Iridium::Platform
