#include "lol/tools/web/limiter.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <tuple>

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
        waiter->wake = std::make_shared<Wake>(ex, 1);
        waiters_.push_back(waiter);
    }
    // Completes when release() sends the wake, or with an error when this coroutine is cancelled.
    // A cancellation already pending throws at the co_await itself: caught, so the waiter is
    // still taken out of the queue (or its granted slot given back) below.
    boost::system::error_code ec;
    try {
        std::tie(ec) = co_await waiter->wake->async_receive(asio::as_tuple(asio::use_awaitable));
    } catch (const boost::system::system_error& e) {
        ec = e.code();
    }
    bool granted = false;
    {
        const std::scoped_lock lock(mutex_);
        granted = waiter->granted;
        if (!granted) {
            std::erase(waiters_, waiter);
        }
    }
    if (ec || !granted) {
        if (granted) {
            release(); // handed a slot while being cancelled: give it back
        }
        throw boost::system::system_error(ec ? ec : asio::error::operation_aborted);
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
    // One wake per waiter into a one-slot buffer: it always fits, from any thread.
    (void)next->wake->try_send(boost::system::error_code{});
}

std::size_t Semaphore::available() const {
    const std::scoped_lock lock(mutex_);
    return free_;
}

} // namespace lol::tools::web
