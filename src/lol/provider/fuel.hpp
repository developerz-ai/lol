#pragma once

// Fuel: how much a provider has left (docs/idea/02-providers-and-profiles.md § Fuel).
// Readings come from a router pool's status (and its /events stream), OpenRouter's key endpoint,
// and any response's rate-limit headers. A usage-limit notice (a 429 whose reset is far away, or
// a body saying the account limit is hit) is an account condition: the provider is exhausted until
// the stated reset, and the router parks instead of burning retries.

#include "lol/net/https_client.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace lol::provider {

struct FuelReading {
    std::string label{};                   // "pool 4/5 ready" · "OR $41 left" · "82% left"
    std::optional<double> left_fraction{}; // 0..1 when known
    std::optional<SystemTime> reset_at{};  // when more fuel arrives, when known
    bool exhausted = false;

    bool operator==(const FuelReading&) const = default;
};

// --- pure parsers -------------------------------------------------------------------------------

// "2026-12-14T19:05:00Z", "2026-12-14T19:05:00.123+02:00".
[[nodiscard]] std::optional<SystemTime> parse_rfc3339(std::string_view text);
// "Wed, 21 Oct 2015 07:28:00 GMT".
[[nodiscard]] std::optional<SystemTime> parse_http_date(std::string_view text);
// OpenAI-style reset durations: "1s", "6m0s", "20ms", "1h2m3.5s".
[[nodiscard]] std::optional<std::chrono::milliseconds> parse_duration(std::string_view text);

// `retry-after-ms`, then `retry-after` (seconds or an HTTP date).
[[nodiscard]] std::optional<std::chrono::milliseconds>
retry_after(std::span<const net::Header> headers, SystemTime now);

// anthropic-ratelimit-* and x-ratelimit-* headers → the scarcest window.
[[nodiscard]] std::optional<FuelReading>
reading_from_rate_limit_headers(std::span<const net::Header> headers, SystemTime now);

// OpenRouter GET /api/v1/key → "OR $41 left"; nullopt for a key without a limit.
[[nodiscard]] std::optional<FuelReading> reading_from_openrouter_key(std::string_view body,
                                                                     SystemTime now);

// Router pool status (`GET /v1/pools/<pool>/status`, and each `/events` payload):
// {"pool": "...", "accounts": [{"id": "...", "state": "ready|cooling_down|exhausted",
//   "resetAt": "<RFC 3339>"}]}.
[[nodiscard]] std::optional<FuelReading> reading_from_pool_status(std::string_view body);

// Usage limits that are waits, not failures: a 429/402/529 whose reset (retry-after, a
// `resetAt`/`reset_at`/"resets at" in the body, or the exhausted rate-limit window) is at least
// a minute away. Short waits stay ordinary retries.
[[nodiscard]] std::optional<SystemTime> usage_limit_reset(const Error& error, SystemTime now);

// --- shared state -------------------------------------------------------------------------------

// Latest reading per provider name. Shared by every agent and subagent, so it locks.
class FuelGauge {
public:
    void update(std::string_view provider, FuelReading reading);
    void mark_exhausted(std::string_view provider, SystemTime until);

    [[nodiscard]] std::optional<FuelReading> reading(std::string_view provider) const;
    // The reset time while the provider is exhausted and the reset is still ahead.
    [[nodiscard]] std::optional<SystemTime> exhausted_until(std::string_view provider,
                                                            SystemTime now) const;

private:
    mutable std::mutex mutex_;
    std::map<std::string, FuelReading, std::less<>> readings_{};
};

// --- fetches ------------------------------------------------------------------------------------

[[nodiscard]] boost::asio::awaitable<std::expected<std::optional<FuelReading>, Error>>
read_openrouter_key(Transport& transport, const Endpoint& endpoint, SystemTime now);

[[nodiscard]] boost::asio::awaitable<std::expected<std::optional<FuelReading>, Error>>
read_pool_status(Transport& transport, const Endpoint& endpoint, std::string_view pool);

// Follows `GET /v1/pools/<pool>/events` (SSE) and updates the gauge on every payload until the
// stream ends or the caller cancels. Returns the reason the stream ended.
[[nodiscard]] boost::asio::awaitable<std::expected<void, Error>> watch_pool_events(
    Transport& transport, const Endpoint& endpoint, std::string_view pool, FuelGauge& gauge);

} // namespace lol::provider
