#pragma once

// What every watch of GitHub shares (wait.cpp, review.cpp): when to look again, and its end.

#include "lol/tools/forge/gh.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

namespace lol::tools::forge {

struct WaitTiming {
    std::chrono::milliseconds first;
    std::chrono::milliseconds max;
    int error_limit = 0;
};

// However the coroutine that holds this ends: the wait is over, and nobody waits for it any more.
struct Done {
    WaitHandle& h;

    explicit Done(WaitHandle& handle) : h(handle) {}

    Done(const Done&) = delete;
    Done& operator=(const Done&) = delete;
    Done(Done&&) = delete;
    Done& operator=(Done&&) = delete;

    ~Done() {
        h.done = true;
        h.let_go();
    }
};

// When to look again: the pause before a look, each longer than the last, and how many looks in a
// row failed. (The timing is a copy, so a wait that starts after the runner is gone never reads
// it.)
class Looks {
public:
    Looks(const boost::asio::any_io_executor& ex,
          std::shared_ptr<WaitHandle> handle,
          WaitTiming timing,
          std::chrono::milliseconds before_first)
        : timer_(ex), handle_(std::move(handle)), timing_(timing), pause_(before_first) {}

    // Waits for the next look. False: the session is over, and with it the runner.
    boost::asio::awaitable<bool> next() {
        timer_.expires_after(pause_);
        (void)co_await timer_.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
        pause_ = std::min(std::max(pause_ * 2, timing_.first), timing_.max);
        co_return !handle_->stop;
    }

    void soon() { pause_ = timing_.first; }

    // How many in a row, once they are too many; else 0.
    int failed() { return ++errors_ >= timing_.error_limit ? errors_ : 0; }

    void worked() { errors_ = 0; }

private:
    boost::asio::steady_timer timer_;
    std::shared_ptr<WaitHandle> handle_;
    WaitTiming timing_;
    std::chrono::milliseconds pause_;
    int errors_ = 0;
};

} // namespace lol::tools::forge
