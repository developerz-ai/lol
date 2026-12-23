#pragma once

#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <chrono>
#include <exception>
#include <expected>
#include <string>
#include <utility>

namespace lol::app {

// What `task` gives, or why it gave nothing within `limit`. An Esc is no answer: it goes on as the
// exception it came as.
template <class T>
boost::asio::awaitable<std::expected<T, std::string>> within(std::chrono::milliseconds limit,
                                                             boost::asio::awaitable<T> task) {
    namespace asio = boost::asio;
    std::exception_ptr stopped;
    std::string why;
    try {
        co_return co_await asio::co_spawn(co_await asio::this_coro::executor,
                                          std::move(task),
                                          asio::cancel_after(limit, asio::use_awaitable));
    } catch (const std::exception& e) {
        stopped = std::current_exception();
        why = e.what();
    }
    const asio::cancellation_state esc = co_await asio::this_coro::cancellation_state;
    if (esc.cancelled() != asio::cancellation_type::none) {
        std::rethrow_exception(stopped);
    }
    co_return std::unexpected(std::move(why));
}

} // namespace lol::app
