#pragma once

// The seams between the wire layer and the outside world: HTTP, time, and a small persistent
// cache. Production binds them to net::HttpsClient (net_transport.hpp), steady_timer and lol.db;
// tests bind in-process fakes (tests/support/provider_fakes.hpp), so provider tests never sleep
// and never touch the network.

#include "lol/net/error.hpp"
#include "lol/net/https_client.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace lol::provider {

// Same contract as net::HttpsClient::request / stream: a 2xx body goes to `on_chunk` as it
// arrives (return false to stop); any other status's body lands in Response::body.
class Transport {
public:
    Transport() = default;
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    Transport(Transport&&) = delete;
    Transport& operator=(Transport&&) = delete;
    virtual ~Transport() = default;

    virtual boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) = 0;

    virtual boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request request, net::OnChunk on_chunk) = 0;
};

using SystemTime = std::chrono::system_clock::time_point;

// Wall clock (provider resets are wall-clock times) plus waiting, injectable so retry and park
// logic is tested without sleeping.
class Clock {
public:
    Clock() = default;
    Clock(const Clock&) = delete;
    Clock& operator=(const Clock&) = delete;
    Clock(Clock&&) = delete;
    Clock& operator=(Clock&&) = delete;
    virtual ~Clock() = default;

    [[nodiscard]] virtual SystemTime now() const = 0;
    // False when the awaiting coroutine was cancelled before the time was up.
    [[nodiscard]] virtual boost::asio::awaitable<bool>
    sleep_for(std::chrono::milliseconds duration) = 0;
};

// Waits for a time on the wall clock, and no longer than `at_most` of running time. In short steps:
// a timer stands still while the machine sleeps, and the clock can be set meanwhile. False when
// the awaiting coroutine was cancelled.
[[nodiscard]] boost::asio::awaitable<bool>
sleep_until(Clock& clock,
            SystemTime until,
            std::chrono::milliseconds at_most = std::chrono::milliseconds::max());

// system_clock for now(); a steady_timer on the awaiting coroutine's executor for sleeps, so a
// turn's cancellation signal interrupts a backoff or a park.
// `speed` above 1 lets days go by in minutes, for the soak test alone.
class SystemClock final : public Clock {
public:
    explicit SystemClock(int speed = 1)
        : speed_(speed), started_(std::chrono::system_clock::now()) {}

    [[nodiscard]] SystemTime now() const override {
        const auto real = std::chrono::system_clock::now();
        return speed_ == 1 ? real : started_ + ((real - started_) * speed_);
    }

    [[nodiscard]] boost::asio::awaitable<bool>
    sleep_for(std::chrono::milliseconds duration) override;

private:
    int speed_;
    SystemTime started_;
};

// What an error taught about a server is kept for so long: it may be another one by then.
inline constexpr std::chrono::hours kLearnedLife{24 * 7};

// String key → string value, persisted (lol.db `kv` in production). Values that expire carry
// their own timestamp. A failed write costs only a cache miss later, so implementations log
// their own write failures instead of returning them.
class KvCache {
public:
    KvCache() = default;
    KvCache(const KvCache&) = delete;
    KvCache& operator=(const KvCache&) = delete;
    KvCache(KvCache&&) = delete;
    KvCache& operator=(KvCache&&) = delete;
    virtual ~KvCache() = default;

    [[nodiscard]] virtual std::optional<std::string> get(std::string_view key) = 0;
    virtual void put(std::string_view key, std::string_view value) = 0;
    // Writes only while `key` still holds `expected` (nullopt = absent); whether it did. How two
    // lol processes agree on who does a job. A failed write is a no.
    [[nodiscard]] virtual bool replace_if(std::string_view key,
                                          const std::optional<std::string>& expected,
                                          std::string_view value) = 0;
};

} // namespace lol::provider
