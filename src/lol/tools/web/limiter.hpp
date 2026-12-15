#pragma once

// A counting semaphore for coroutines on any executor (fetch: 8 in flight, 2 per host; search: 4).
// Thread-safe. A waiter parks on its own timer; release hands the slot over and wakes it. The timer
// re-arms every 50 ms as a backstop, so a wake that raced the wait's initiation is never lost.

#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>

#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>

namespace lol::tools::web {

class Semaphore {
public:
    explicit Semaphore(std::size_t slots) noexcept : free_(slots) {}

    // Parks until a slot is free; cancellation leaves the queue (or returns a slot it was given).
    [[nodiscard]] boost::asio::awaitable<void> acquire();
    void release();

    [[nodiscard]] std::size_t available() const;

    // Owns one slot; released on scope exit.
    class Permit {
    public:
        explicit Permit(Semaphore& s) noexcept : sem_(&s) {}

        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;

        Permit(Permit&& o) noexcept : sem_(std::exchange(o.sem_, nullptr)) {}

        Permit& operator=(Permit&&) = delete;

        ~Permit() {
            if (sem_ != nullptr) {
                sem_->release();
            }
        }

    private:
        Semaphore* sem_;
    };

    [[nodiscard]] boost::asio::awaitable<Permit> take() {
        co_await acquire();
        co_return Permit(*this);
    }

private:
    struct Waiter {
        std::shared_ptr<boost::asio::steady_timer> timer;
        bool granted = false;
    };

    mutable std::mutex mutex_;
    std::size_t free_;
    std::deque<std::shared_ptr<Waiter>> waiters_;
};

} // namespace lol::tools::web
