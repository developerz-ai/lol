// GCC's -Wnull-dereference runs after inlining and, under -fsanitize=thread, fires inside Asio,
// Beast and libstdc++ headers (the false positive src/boost_impl.cpp is exempted from in
// CMakeLists.txt). It is silenced for header code only: this file's own code keeps the warning.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#include "lol/net/dial.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <format>
#include <memory>
#pragma GCC diagnostic pop

namespace lol::net::detail {

namespace {

namespace asio = boost::asio;
using asio::ip::tcp;
using Clock = std::chrono::steady_clock;

constexpr auto kTuple = asio::as_tuple(asio::use_awaitable);

// Everything here runs on one strand, so the race state needs no lock.
struct Race {
    explicit Race(const asio::any_io_executor& ex) : wake(ex) {}

    std::vector<std::unique_ptr<tcp::socket>> sockets;
    std::optional<std::size_t> winner;
    std::size_t failed = 0;
    boost::system::error_code last_error;
    asio::steady_timer wake;

    void close_losers() {
        for (std::size_t i = 0; i < sockets.size(); ++i) {
            if (sockets[i] && (!winner || *winner != i)) {
                boost::system::error_code ignored; // closing a socket that never connected
                sockets[i]->close(ignored);
            }
        }
    }
};

asio::awaitable<void> attempt(std::shared_ptr<Race> race, std::size_t index, tcp::endpoint ep) {
    auto [ec] = co_await race->sockets[index]->async_connect(ep, kTuple);
    if (ec) {
        ++race->failed;
        race->last_error = ec;
    } else if (!race->winner) {
        race->winner = index;
    }
    race->wake.cancel();
}

// Out-parameter because co_spawn needs a default-constructible result.
asio::awaitable<std::expected<void, Error>> run_race(std::vector<tcp::endpoint> endpoints,
                                                     std::chrono::milliseconds delay,
                                                     std::chrono::milliseconds timeout,
                                                     std::optional<tcp::socket>& out) {
    auto ex = co_await asio::this_coro::executor;
    auto race = std::make_shared<Race>(ex);
    const auto deadline = Clock::now() + timeout;
    auto next_start = Clock::now();
    std::size_t started = 0;
    const std::size_t total = endpoints.size();

    for (;;) {
        if (const std::optional<std::size_t> winner = race->winner) {
            out.emplace(std::move(*race->sockets[*winner]));
            race->close_losers();
            co_return std::expected<void, Error>{};
        }
        if (race->failed == total) {
            co_return std::unexpected(
                make_error(Code::connect,
                           std::format("connect to {} failed: {}",
                                       endpoints.front().address().to_string(),
                                       race->last_error.message())));
        }
        const auto now = Clock::now();
        if (now >= deadline) {
            race->close_losers();
            co_return std::unexpected(
                make_error(Code::timeout, std::format("connect timed out after {}", timeout)));
        }
        if (started < total && (now >= next_start || race->failed == started)) {
            race->sockets.push_back(std::make_unique<tcp::socket>(ex));
            asio::co_spawn(ex, attempt(race, started, endpoints[started]), asio::detached);
            ++started;
            next_start = now + delay;
        }
        race->wake.expires_at(started < total ? std::min(next_start, deadline) : deadline);
        (void)co_await race->wake.async_wait(kTuple);
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            race->close_losers();
            co_return std::unexpected(make_error(Code::cancelled, "connect cancelled"));
        }
    }
}

} // namespace

std::vector<tcp::endpoint> interleave_families(std::span<const tcp::endpoint> endpoints) {
    std::vector<tcp::endpoint> v6;
    std::vector<tcp::endpoint> v4;
    for (const auto& ep : endpoints) {
        (ep.address().is_v6() ? v6 : v4).push_back(ep);
    }
    std::vector<tcp::endpoint> out;
    out.reserve(endpoints.size());
    for (std::size_t i = 0; i < std::max(v6.size(), v4.size()); ++i) {
        if (i < v6.size()) {
            out.push_back(v6[i]);
        }
        if (i < v4.size()) {
            out.push_back(v4[i]);
        }
    }
    return out;
}

asio::awaitable<std::expected<tcp::socket, Error>> dial(std::vector<tcp::endpoint> endpoints,
                                                        std::chrono::milliseconds delay,
                                                        std::chrono::milliseconds timeout) {
    if (endpoints.empty()) {
        co_return std::unexpected(make_error(Code::resolve, "no addresses to connect to"));
    }
    auto ex = co_await asio::this_coro::executor;
    std::optional<tcp::socket> socket;
    auto result =
        co_await asio::co_spawn(asio::make_strand(ex),
                                run_race(interleave_families(endpoints), delay, timeout, socket),
                                asio::use_awaitable);
    if (!result) {
        co_return std::unexpected(std::move(result.error()));
    }
    if (!socket) { // run_race reports success only after filling it
        co_return std::unexpected(make_error(Code::connect, "connect finished without a socket"));
    }
    co_return std::move(*socket);
}

} // namespace lol::net::detail
