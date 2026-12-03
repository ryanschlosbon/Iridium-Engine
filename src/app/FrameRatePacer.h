#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace Iridium {

    // Interactive frame-rate limit (Edit > Preferences): decides when the next
    // frame may start. Deadlines advance by one period per frame so the
    // cadence holds even when individual frames vary; a frame that runs more
    // than one period late restarts the cadence instead of letting the
    // following frames race to catch up. Pure scheduling logic; the caller
    // performs the wait (Platform::PreciseWait).
    class FrameRatePacer final {
    public:
        using Clock = std::chrono::steady_clock;

        // Returns the time the frame starting at `now` should wait for, or
        // nothing to start at once. `framesPerSecond` 0 disables the limit.
        [[nodiscard]] std::optional<Clock::time_point> nextFrameStart(
            uint32_t framesPerSecond, Clock::time_point now) noexcept {
            if (framesPerSecond == 0) {
                rate_ = 0;
                return std::nullopt;
            }
            const Clock::duration period = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double>(1.0 / static_cast<double>(framesPerSecond)));
            if (framesPerSecond != rate_ || now - deadline_ > period) {
                rate_ = framesPerSecond;
                deadline_ = now + period;
                return std::nullopt;
            }
            const Clock::time_point start = deadline_;
            deadline_ += period;
            return start > now ? std::optional<Clock::time_point>(start) : std::nullopt;
        }

    private:
        uint32_t rate_ = 0;
        Clock::time_point deadline_{};
    };

} // namespace Iridium
