#include "lol/tools/web/limiter.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <chrono>

namespace lol::tools::web {

namespace asio = boost::asio;

asio::awaitable<void> Semaphore::acquire() {
    auto waiter = std::make_shared<Waiter>();
    const auto ex = co_await asio::this_coro::executor;
    {
        const std::scoped_lock lock(mutex_);
        if (free_ > 0 && waiters_.empty()) {
            --free_;
            co_return;
        }
        waiter->timer = std::make_shared<asio::steady_timer>(ex);
        waiters_.push_back(waiter);
    }
    for (;;) {
        waiter->timer->expires_after(std::chrono::milliseconds(50));
        (void)co_await waiter->timer->async_wait(asio::as_tuple(asio::use_awaitable));
        const auto cs = co_await asio::this_coro::cancellation_state;
        bool granted = false;
        {
            const std::scoped_lock lock(mutex_);
            granted = waiter->granted;
            if (!granted && cs.cancelled() != asio::cancellation_type::none) {
                std::erase(waiters_, waiter);
            }
        }
        if (cs.cancelled() != asio::cancellation_type::none) {
            if (granted) {
                release(); // handed a slot while being cancelled: give it back
            }
            throw boost::system::system_error(asio::error::operation_aborted);
        }
        if (granted) {
            co_return;
        }
    }
}

void Semaphore::release() {
    std::shared_ptr<Waiter> next;
    {
        const std::scoped_lock lock(mutex_);
        if (waiters_.empty()) {
            ++free_;
            return;
        }
        next = waiters_.front();
        waiters_.pop_front();
        next->granted = true;
    }
    // Wake it on its own executor; the 50 ms re-arm covers a wake that lands before the wait.
    asio::post(next->timer->get_executor(), [timer = next->timer] { timer->cancel(); });
}

std::size_t Semaphore::available() const {
    const std::scoped_lock lock(mutex_);
    return free_;
}

} // namespace lol::tools::web
