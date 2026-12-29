#pragma once

// Disk and CPU work of the search tools on the blocking pool (12-architecture: never on an agent's
// strand, never on threads of their own). Two primitives:
// - Crew: the caller plus up to N helpers posted to the pool share one job (a parallel walk, an
//   index build). The caller always works too, so a saturated pool only slows the job down.
// - offload(): a blocking function run on the pool while the agent's coroutine waits; cancelling
//   that coroutine asks the function to stop through its stop_token and waits for it to return.

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <type_traits>
#include <utility>

namespace lol::tools {

// How many helpers a parallel job asks the pool for: one per core beyond the caller, at most 7.
[[nodiscard]] std::size_t crew_helpers() noexcept;

// Posts `helpers` calls of job(1 … helpers) to `pool` (none when it is empty); the caller is
// worker 0 and runs its own share. close() (or the destructor) shuts the door: a helper not
// started by then never runs the job, and close() returns once every helper that did start has
// returned. The job must end by itself (a shared stop flag, an exhausted work list).
class Crew {
public:
    Crew(const boost::asio::any_io_executor& pool,
         std::size_t helpers,
         std::function<void(std::size_t worker)> job);

    Crew(const Crew&) = delete;
    Crew& operator=(const Crew&) = delete;
    Crew(Crew&&) = delete;
    Crew& operator=(Crew&&) = delete;

    ~Crew() { close(); }

    void close() noexcept;

private:
    struct Door {
        std::mutex m;
        std::condition_variable idle;
        bool closed = false;
        std::size_t running = 0;
        std::function<void(std::size_t)> job;
    };

    std::shared_ptr<Door> door_; // shared with the posted helpers: one may start after close()
};

// Runs fn(stop_token) on `pool` and resumes the caller with its result on the caller's executor.
// Cancelling the caller requests stop and still waits for fn to return (it may use the caller's
// data); fn's result, partial or not, is returned. An exception from fn is rethrown to the caller,
// and a pool that shuts down before fn ran resumes the caller with an exception too: the caller
// never waits for ever. The completion crosses threads through a concurrent channel, so the
// caller's executor need not be a strand. An empty pool runs fn inline. The pool must be joined
// before the caller's executor is destroyed: its last send still touches that executor.
template <class Fn>
[[nodiscard]] boost::asio::awaitable<std::invoke_result_t<Fn&, std::stop_token>>
offload(const boost::asio::any_io_executor& pool, Fn fn) {
    namespace asio = boost::asio;
    using R = std::invoke_result_t<Fn&, std::stop_token>;
    if (!pool) {
        co_return fn(std::stop_token{});
    }
    using Done = asio::experimental::concurrent_channel<void(boost::system::error_code)>;

    struct Shared {
        explicit Shared(const asio::any_io_executor& ex) : done(ex, 1) {}

        Done done; // one message, sent from the pool thread once fn is over (or never ran)
        std::optional<R> result;
        std::exception_ptr error;
        std::stop_source stop;
    };

    // Sends the completion however the posted job ends: run, thrown, or destroyed unrun.
    struct Completion {
        std::shared_ptr<Shared> shared;

        explicit Completion(std::shared_ptr<Shared> s) : shared(std::move(s)) {}

        Completion(const Completion&) = delete;
        Completion& operator=(const Completion&) = delete;
        Completion(Completion&&) = delete;
        Completion& operator=(Completion&&) = delete;

        ~Completion() {
            if (!shared->result && !shared->error) {
                shared->error = std::make_exception_ptr(
                    std::runtime_error("the blocking pool shut down before the work ran"));
            }
            (void)shared->done.try_send(boost::system::error_code{});
        }
    };

    auto shared = std::make_shared<Shared>(co_await asio::this_coro::executor);
    // Shared by the handler's copies: the last one gone (run, or dropped by a pool shutting down)
    // sends the completion.
    asio::post(pool, [done = std::make_shared<Completion>(shared), &fn] {
        auto& s = *done->shared;
        try {
            s.result.emplace(fn(s.stop.get_token()));
        } catch (...) {
            s.error = std::current_exception();
        }
    });
    // The Esc reaches fn the moment it is emitted, not when this coroutine next runs: fn may be
    // about to commit (a lock it waited for just came free) while the cancelled receive is still
    // queued on the caller's executor. request_stop() is thread-safe; the handler then cancels
    // the receive as the slot would have.
    auto state = co_await asio::this_coro::cancellation_state;
    if (state.cancelled() != asio::cancellation_type::none) {
        shared->stop.request_stop(); // cancelled before it got here
    }
    asio::cancellation_signal receive_cancel;
    auto slot = state.slot();
    if (slot.is_connected()) {
        slot.assign([&stop = shared->stop, &receive_cancel](asio::cancellation_type type) {
            stop.request_stop();
            receive_cancel.emit(type);
        });
    }
    auto awaited = co_await shared->done.async_receive(
        asio::bind_cancellation_slot(receive_cancel.slot(), asio::as_tuple(asio::use_awaitable)));
    auto& [ec] = awaited;
    if (slot.is_connected()) {
        slot.clear();
    }
    if (ec) { // the caller was cancelled: fn was asked to stop, wait it out
        shared->stop.request_stop();
        // the coroutine is marked cancelled: cleared, or the wait below would throw at once
        co_await asio::this_coro::reset_cancellation_state();
        (void)co_await shared->done.async_receive(asio::bind_cancellation_slot(
            asio::cancellation_slot(), asio::as_tuple(asio::use_awaitable)));
    }
    std::optional<R>& result = shared->result;
    if (!result) { // fn threw, or never ran: the error is set either way
        std::rethrow_exception(shared->error);
    }
    co_return std::move(*result);
}

} // namespace lol::tools
