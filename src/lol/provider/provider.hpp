#pragma once

// One endpoint, one streaming call: encode → POST → SSE → decode → events + the assembled
// Message. No retry here except one re-send after a 400 taught a quirk; retry, failover and
// parking live in the router.

#include "lol/provider/dialect.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/events.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/message.hpp"
#include "lol/provider/request.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <mutex>
#include <string>

namespace lol::provider {

struct ProviderDeps {
    Transport& transport;
    KvCache* cache = nullptr;     // learned quirks per host; nullptr = this process only
    FuelGauge* gauge = nullptr;   // fed from every response's rate-limit headers
    const Clock* clock = nullptr; // for fuel readings; required when gauge is set
};

class Provider {
public:
    // Loads the quirks learned for this host earlier, when a cache is given.
    Provider(Endpoint endpoint, ProviderDeps deps);

    [[nodiscard]] const std::string& name() const { return name_; }

    [[nodiscard]] const std::string& profile() const { return profile_; }

    [[nodiscard]] Dialect dialect() const { return dialect_; }

    // A copy: quirks may be learned concurrently.
    [[nodiscard]] Endpoint endpoint() const;

    // From the next request on.
    void set_key(std::string key);

    // Streams one turn. Events reach `sink` as they arrive; the result is the whole assistant
    // Message (model and provider filled in), or why there is none.
    [[nodiscard]] boost::asio::awaitable<std::expected<Message, Error>>
    stream(const Request& request, EventSink& sink);

private:
    // Learns from a 400 to the encoding made with `tried`; true when a re-send may succeed.
    [[nodiscard]] bool learn(std::string_view body, const Quirks& tried);

    std::string name_{};
    std::string profile_{};
    Dialect dialect_{};
    ProviderDeps deps_;
    mutable std::mutex mutex_;
    Endpoint endpoint_; // guarded by mutex_ (quirks change on learning)
};

// KvCache key for the quirks learned on a host.
[[nodiscard]] std::string quirks_cache_key(std::string_view host);

} // namespace lol::provider
