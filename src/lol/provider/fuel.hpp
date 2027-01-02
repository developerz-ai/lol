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
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::provider {

// A quota window of a source's accounts ("five_hour", "seven_day_opus": the gateway's words).
struct PoolWindow {
    std::string name{};
    double used = 0; // 0..1, the mean of the accounts that report it
    std::optional<SystemTime> resets_at{};
    // A cap on spending, in USD, and what is left of it: both or neither.
    std::optional<double> limit_usd{};
    std::optional<double> left_usd{};

    bool operator==(const PoolWindow&) const = default;
};

// What lol's own key used of a source since the start of the UTC day.
struct PoolUsage {
    std::int64_t requests = 0;
    std::int64_t tokens = 0;
    std::optional<double> cost_usd{}; // unset: no known price; 0: a plan paid

    bool operator==(const PoolUsage&) const = default;
};

// The accounts of one vendor behind a gateway.
struct PoolSource {
    std::string id{};      // ModelInfo::source
    std::string billing{}; // what most of its accounts are: "subscription", "metered", "free"
    int accounts = 0;
    int ready = 0;
    int cooling = 0;
    int exhausted = 0;
    int needs_login = 0;
    int disabled = 0;
    std::optional<SystemTime> back_at{}; // the first cooling account is back, when that is known
    std::vector<PoolWindow> windows{};
    std::optional<PoolUsage> usage{};

    bool operator==(const PoolSource&) const = default;
};

struct FuelReading {
    std::string label{};                   // "pool 4/5 ready" · "$41.70 of $50 left" · "82% left"
    std::optional<double> left_fraction{}; // 0..1 when known
    std::optional<SystemTime> reset_at{};  // when more fuel arrives, when known
    bool exhausted = false;
    // The account itself, as its owner's page says it: no request window takes its place.
    bool account = false;
    std::vector<PoolSource> sources{}; // a gateway's pool, one by one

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
// "pool 4/5 ready, 1 needs login", the earliest cooldown as the reset, and each source by itself:
// {"active", "cooling_down", "exhausted", "disabled"} and, from a newer router, {"billing":
// {"<class>": accounts}, "windows": [{"window", "used", "resets_at", "limit_usd", "left_usd"}],
// "usage": {"requests", "tokens", "cost_usd"}}. What is missing or makes no sense stays unsaid; the
// label counts every account, of the sources the first 64 are kept. nullopt: no accounts.
[[nodiscard]] std::optional<FuelReading> reading_from_router_providers(std::string_view body);
// A gateway's name for a source, a billing class or a window at the length lol keeps: it reaches
// the screen. The model list and the pool both cut by it, so a source has one name in both.
[[nodiscard]] std::string gateway_word(std::string_view said);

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
    // `accounts`: whose quota it is, as Park names them. `seen`: asked_again() as the request went
    // out that was refused. A refusal from before the last of them says nothing: the user's word is
    // newer.
    void mark_exhausted(std::string_view provider,
                        std::string_view model,
                        SystemTime until,
                        std::string accounts = {},
                        std::optional<std::uint64_t> seen = {});
    // Another key or URL goes by this name now: what the old one had left, or had used up, is no
    // word on it.
    void forget(std::string_view provider);
    // The user wrote, or picked a model: they may have topped up, and no reset says so. Every model
    // is asked for real once more, by those in wait_until() at once; one that refuses again is
    // mark_exhausted() until the time it says then. That is the answer for everybody: who has not
    // asked by then does not.
    void ask_again();
    // How often that was called: what wait_until() and mark_exhausted() go by.
    [[nodiscard]] std::uint64_t asked_again() const;
    // Waits for `until`, or for an ask_again() after the first `seen` of them. False when the
    // awaiting coroutine was cancelled.
    [[nodiscard]] boost::asio::awaitable<bool>
    wait_until(Clock& clock, SystemTime until, std::uint64_t seen);

    [[nodiscard]] std::optional<FuelReading> reading(std::string_view provider) const;
    // The reset time while the model, or all the provider has (a gateway without an account), is
    // out of fuel and the reset is still ahead.
    [[nodiscard]] std::optional<SystemTime>
    exhausted_until(std::string_view provider, std::string_view model, SystemTime now) const;
    // As mark_exhausted() was told last.
    [[nodiscard]] std::string accounts_of(std::string_view provider, std::string_view model) const;

private:
    mutable std::mutex mutex_;
    std::map<std::string, FuelReading, std::less<>> readings_{};

    struct Spent {
        SystemTime until{};
        std::string accounts{};
    };

    std::map<std::pair<std::string, std::string>, Spent> spent_{}; // {provider, model} →
    std::uint64_t asked_again_ = 0;
    std::vector<std::weak_ptr<std::function<void()>>> waiting_{}; // each ends a wait_until()
};

// --- fetches ------------------------------------------------------------------------------------

// What is left behind the key: OpenRouter's `GET /key`, else a gateway's `GET /providers` (what its
// accounts can serve now, for this key's scope).
[[nodiscard]] boost::asio::awaitable<std::expected<std::optional<FuelReading>, Error>>
read_account(Transport& transport, const Endpoint& endpoint);

} // namespace lol::provider
