#pragma once

// The three wire dialects (docs/idea/15-contracts.md § 2). Encoders are pure: Request →
// net::Request. Decoders turn one SSE event at a time into StreamEvents; they keep only the
// small state a dialect needs (open blocks, index → tool-call id).

#include "lol/net/https_client.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/events.hpp"
#include "lol/provider/request.hpp"

#include <memory>
#include <string_view>

namespace lol::provider {

// Quirks are applied here and only here.
[[nodiscard]] net::Request encode_anthropic(const Endpoint& endpoint, const Request& request);
[[nodiscard]] net::Request encode_openai_chat(const Endpoint& endpoint, const Request& request);
[[nodiscard]] net::Request encode_openai_responses(const Endpoint& endpoint,
                                                   const Request& request);
[[nodiscard]] net::Request encode(const Endpoint& endpoint, const Request& request);

class Decoder {
public:
    Decoder() = default;
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    Decoder(Decoder&&) = delete;
    Decoder& operator=(Decoder&&) = delete;
    virtual ~Decoder() = default;

    // One SSE event. A malformed payload is reported as ProviderError{status 0}.
    virtual void on_event(std::string_view event, std::string_view data, EventSink& out) = 0;

    // End of body: flushes what the dialect leaves implicit (open tool calls, a stop that only
    // `[DONE]` or the close implied).
    virtual void finish(EventSink& out) = 0;
};

[[nodiscard]] std::unique_ptr<Decoder> make_decoder(Dialect dialect);

// Thinking is replayed only to the provider that produced it (contracts § 1).
[[nodiscard]] inline bool replays_thinking(const Message& message, const Endpoint& endpoint) {
    return message.role == Role::assistant && message.provider == endpoint.name;
}

} // namespace lol::provider
