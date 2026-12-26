#pragma once

#include "lol/provider/error.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/system_error.hpp>

#include <chrono>
#include <exception>
#include <expected>
#include <string>
#include <utility>

namespace lol::app {

// A cancelled call may say so in what it returns, and net::HttpsClient does: no answer either.
template <class T>
bool was_cancelled(const T& answer) {
    if constexpr (requires { answer.error().kind == provider::ErrorKind::cancelled; }) {
        return !answer && answer.error().kind == provider::ErrorKind::cancelled;
    } else {
        return false;
    }
}

// What `task` gives, or why it gave nothing within `limit`. An Esc is no answer: it goes on as the
// exception it came as.
template <class T>
boost::asio::awaitable<std::expected<T, std::string>> within(std::chrono::milliseconds limit,
                                                             boost::asio::awaitable<T> task) {
    namespace asio = boost::asio;
    std::exception_ptr stopped;
    std::string why;
    try {
        auto answer = co_await asio::co_spawn(co_await asio::this_coro::executor,
                                              std::move(task),
                                              asio::cancel_after(limit, asio::use_awaitable));
        if (!was_cancelled(answer)) {
            co_return std::move(answer);
        }
        stopped =
            std::make_exception_ptr(boost::system::system_error(asio::error::operation_aborted));
        why = "cancelled";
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
