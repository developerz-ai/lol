#pragma once

// Fuel: how much a provider has left (docs/idea/02-providers-and-profiles.md § Fuel).
// Readings come from a gateway's provider listing, OpenRouter's key endpoint,
// and any response's rate-limit headers. A usage-limit notice (a 429 whose reset is far away, or
// a body saying the account limit is hit) is an account condition: the model is out of fuel at that
// provider until the stated reset, and the router parks instead of burning retries. Only that
// model: behind a gateway another one is served by other accounts, and a vendor limits its models
// apart (a week of Opus).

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
#include <utility>

namespace lol::provider {

struct FuelReading {
    std::string label{};                   // "pool 4/5 ready" · "$41.70 of $50 left" · "82% left"
    std::optional<double> left_fraction{}; // 0..1 when known
    std::optional<SystemTime> reset_at{};  // when more fuel arrives, when known
    bool exhausted = false;
    // The account itself, as its owner's page says it: no request window takes its place.
    bool account = false;

    bool operator==(const FuelReading&) const = default;
};

// --- pure parsers -------------------------------------------------------------------------------

// "2026-12-14T19:05:00Z", "2026-12-14T19:05:00.123+02:00".
[[nodiscard]] std::optional<SystemTime> parse_rfc3339(std::string_view text);
// "Wed, 21 Oct 2015 07:28:00 GMT".
[[nodiscard]] std::optional<SystemTime> parse_http_date(std::string_view text);
// OpenAI-style reset durations: "1s", "6m0s", "20ms", "1h2m3.5s".
[[nodiscard]] std::optional<std::chrono::milliseconds> parse_duration(std::string_view text);

// `retry-after-ms`, then `retry-after` (seconds or an HTTP date). A wait past the longest park
// (eight days) is a wrong number: none.
[[nodiscard]] std::optional<std::chrono::milliseconds>
retry_after(std::span<const net::Header> headers, SystemTime now);

// anthropic-ratelimit-* and x-ratelimit-* headers → the scarcest window.
[[nodiscard]] std::optional<FuelReading>
reading_from_rate_limit_headers(std::span<const net::Header> headers, SystemTime now);

// Whether this provider tells what is left of the key's credit (OpenRouter).
[[nodiscard]] bool sells_credit(std::string_view base_url);
// OpenRouter GET /api/v1/key → "$41.70 of $50 left"; nullopt for a key without a cap.
[[nodiscard]] std::optional<FuelReading> reading_from_openrouter_key(std::string_view body);

// A gateway's own pool (multi-ai-router `GET /v1/providers`): {"data": [{"id", "accounts",
// "available", "needs_reauth", "cooling": [{"cooldown_until": "<RFC 3339>" | null}]}]} →
// "pool 4/5 ready, 1 needs login", the earliest cooldown as the reset. nullopt: no accounts.
[[nodiscard]] std::optional<FuelReading> reading_from_router_providers(std::string_view body);

// Usage limits that are waits, not failures: a 429/402/529, or OpenRouter's 403 for a spent
// budget, whose reset (retry-after, a `resetAt`/`reset_at`/"resets at" in the body, or the
// exhausted rate-limit window) is at least a minute away. Short waits stay ordinary retries.
[[nodiscard]] std::optional<SystemTime> usage_limit_reset(const Error& error, SystemTime now);

// --- shared state -------------------------------------------------------------------------------

// Latest reading per provider name, and which models are out of fuel. Shared by every agent and
// subagent, so it locks.
class FuelGauge {
public:
    void update(std::string_view provider, FuelReading reading);
    void mark_exhausted(std::string_view provider, std::string_view model, SystemTime until);

    [[nodiscard]] std::optional<FuelReading> reading(std::string_view provider) const;
    // The reset time while the model, or all the provider has (a gateway without an account), is
    // out of fuel and the reset is still ahead.
    [[nodiscard]] std::optional<SystemTime>
    exhausted_until(std::string_view provider, std::string_view model, SystemTime now) const;

private:
    mutable std::mutex mutex_;
    std::map<std::string, FuelReading, std::less<>> readings_{};
    std::map<std::pair<std::string, std::string>, SystemTime> spent_{}; // {provider, model} → reset
};

// --- fetches ------------------------------------------------------------------------------------

// What is left behind the key: OpenRouter's `GET /key`, else a gateway's `GET /providers` (what its
// accounts can serve now, for this key's scope).
[[nodiscard]] boost::asio::awaitable<std::expected<std::optional<FuelReading>, Error>>
read_account(Transport& transport, const Endpoint& endpoint);

} // namespace lol::provider
