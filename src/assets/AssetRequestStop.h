#pragma once

// One preparation request's stop state. A preparation service used to have a
// single stop source, requested only at shutdown; a request now stops either
// with its service (shutdown) or on its own, when the user cancels it from
// the asset activity bar.

#include <atomic>
#include <functional>
#include <stop_token>

namespace Iridium {

    class AssetRequestStop {
    public:
        explicit AssetRequestStop(std::stop_token serviceStop)
            : link_(std::move(serviceStop), Forward{ &source_ }) {}

        AssetRequestStop(const AssetRequestStop&) = delete;
        AssetRequestStop& operator=(const AssetRequestStop&) = delete;

        // Stopped by the service or by cancel().
        [[nodiscard]] std::stop_token token() const noexcept {
            return source_.get_token();
        }
        // The user cancelled this request. Callable from any thread.
        void cancel() noexcept {
            cancelled_.store(true, std::memory_order_release);
            source_.request_stop();
        }
        // True once cancel() ran (not for a service shutdown).
        [[nodiscard]] bool cancelled() const noexcept {
            return cancelled_.load(std::memory_order_acquire);
        }

    private:
        struct Forward {
            std::stop_source* source;
            void operator()() const noexcept { source->request_stop(); }
        };

        std::stop_source source_;
        std::atomic<bool> cancelled_{ false };
        // Declared last: it may fire during construction.
        std::stop_callback<Forward> link_;
    };

} // namespace Iridium
