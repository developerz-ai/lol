#pragma once

// Internal to lol::net (and its tests): TCP connect with happy eyeballs, the pace of a lookup.

#include "lol/net/error.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace lol::net::detail {

// RFC 8305 § 4 order: alternate families, IPv6 first, keeping each family's order.
[[nodiscard]] std::vector<boost::asio::ip::tcp::endpoint>
interleave_families(std::span<const boost::asio::ip::tcp::endpoint> endpoints);

// Connect to the first endpoint that answers, tried in the order given. Attempt i+1 starts `delay`
// after attempt i, or at once when every running attempt has failed; the first success wins and the
// rest are closed. Code::timeout after `timeout` overall, Code::cancelled when the awaiting
// coroutine is cancelled.
[[nodiscard]] boost::asio::awaitable<std::expected<boost::asio::ip::tcp::socket, Error>>
dial(std::vector<boost::asio::ip::tcp::endpoint> endpoints,
     std::chrono::milliseconds delay,
     std::chrono::milliseconds timeout);

// How long to wait before asking a running name lookup again, `waited` into it: a tenth of that, so
// an answer is noticed at most a tenth late, within 1 to 20 ms.
[[nodiscard]] constexpr std::chrono::milliseconds lookup_pause(std::chrono::milliseconds waited) {
    using std::chrono::milliseconds;
    return std::clamp(waited / 10, milliseconds{1}, milliseconds{20});
}

} // namespace lol::net::detail
