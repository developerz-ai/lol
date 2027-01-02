#pragma once

// One endpoint, one streaming call: encode → POST → SSE → decode → events + the assembled
// Message. No retry here except a re-send after a 400 taught a quirk (two at most); retry, failover
// and parking live in the router.

#include "lol/provider/dialect.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/events.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/message.hpp"
#include "lol/provider/request.hpp"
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

struct ProviderDeps {
    Transport& transport;
    KvCache* cache = nullptr;     // learned quirks per host and model; nullptr = this process
                                  // only
    FuelGauge* gauge = nullptr;   // fed from every response's rate-limit headers
    const Clock* clock = nullptr; // for fuel readings; required when gauge is set
};

class Provider {
public:
    // What earlier 400s taught is read from the cache per model, on its first request.
    Provider(Endpoint endpoint, ProviderDeps deps);

    [[nodiscard]] const std::string& name() const { return name_; }

    [[nodiscard]] const std::string& profile() const { return profile_; }

    [[nodiscard]] Dialect dialect() const { return dialect_; }

    // A copy, with the host's quirks (a model's learned ones: quirks_for).
    [[nodiscard]] Endpoint endpoint() const;

    // The quirks `model` is sent with: the host's, behind a gateway those of the model's vendor,
    // with what 400s taught for it.
    [[nodiscard]] Quirks quirks_for(std::string_view model, std::string_view stands_for = {});

    // Whether `model` is told a level above `high`: a 400 may have taught that it takes none, or no
    // level at all.
    [[nodiscard]] bool says_over_high(std::string_view model, std::string_view stands_for);

    // From the next request on.
    void set_key(std::string key);

    // Whether its host has Request::keep_warm and has not refused it (kLearnedLife).
    [[nodiscard]] bool keeps_warm(const Request& request);

    // The request that Request::keep_warm asks for: a reply without a word, whose usage says what
    // was read. A 400 ends keeps_warm() for this model: nothing else of it is new to the host.
    [[nodiscard]] boost::asio::awaitable<std::expected<Message, Error>>
    keep_warm(const Request& request);

    // Streams one turn. Events reach `sink` as they arrive; the result is the whole assistant
    // Message (model and provider filled in), or why there is none. What a 400 teaches is sent
    // again at once, but for a level above `high` with the reply of its length
    // (Request::longest_reply): that 400 is the error, and the caller asks for the usual one. A
    // request with pictures as large as one that was over_size() is refused here, as that was.
    [[nodiscard]] boost::asio::awaitable<std::expected<Message, Error>>
    stream(const Request& request, EventSink& sink);

private:
    // What 400s taught about one model on this host (quirks:v4:<host>:<model>, kLearnedLife), and
    // which model a gateway's reply said it was.
    struct Learned {
        Quirks quirks{};
        std::optional<ThinkingForm> thinking{};
        std::string stands_for{};
    };

    [[nodiscard]] SystemTime now() const;
    // The endpoint as `model` is sent to: the host's, with what 400s taught for that model.
    // `stands_for`: Request::stands_for.
    [[nodiscard]] Endpoint endpoint_for(std::string_view model, std::string_view stands_for);
    // Loaded from the cache on first use. Requires mutex_.
    [[nodiscard]] Learned& learned_for(std::string_view model, std::string_view stands_for);
    // A gateway's reply names the model that answered: where neither the id nor the list said what
    // that is, the next request has its vendor's quirks.
    void note_served(const Request& request, std::span<const net::Header> headers);
    // The size from which its host refuses `request`, as far as it has shown; 0: nobody knows.
    [[nodiscard]] std::size_t too_large(const Request& request) const;
    // `error`, to a request of so many bytes, may be over_size(): then that size is remembered.
    void note_size(Error& error, std::size_t bytes);
    // Requires mutex_.
    void remember(std::string_view model, const Learned& learned);
    // Learns from a 400 to `sent` (the body encoded with `tried`): a quirk, or in the Anthropic
    // format the other thinking form. True when a re-send may succeed.
    [[nodiscard]] bool learn(std::string_view body,
                             std::string_view sent,
                             const Endpoint& tried,
                             const Request& request);

    std::string name_{};
    std::string profile_{};
    Dialect dialect_{};
    ProviderDeps deps_;
    mutable std::mutex mutex_;
    Endpoint endpoint_;                                     // guarded by mutex_
    std::map<std::string, Learned, std::less<>> learned_{}; // per model, guarded by mutex_
    // The smallest request its host refused as over_size(); 0: none. Guarded by mutex_. For as long
    // as this lol runs: who owns a proxy may have changed it by the next.
    std::size_t too_large_ = 0;
};

// KvCache key for what 400s taught about a model on a host.
[[nodiscard]] std::string quirks_cache_key(std::string_view host, std::string_view model);

} // namespace lol::provider
