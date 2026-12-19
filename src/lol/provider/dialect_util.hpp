#pragma once

// Helpers shared by the three dialect .cpp files. Internal to src/lol/provider.

#include "lol/provider/dialect.hpp"

#include <boost/json/monotonic_resource.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace lol::provider::detail {

[[nodiscard]] std::unique_ptr<Decoder> make_anthropic_decoder();
[[nodiscard]] std::unique_ptr<Decoder> make_openai_chat_decoder();
[[nodiscard]] std::unique_ptr<Decoder> make_openai_responses_decoder();

// Each SSE payload is parsed into a stack arena: a typical delta never touches the heap, and
// everything it allocated is gone when the event has been handled.
class EventJson {
public:
    explicit EventJson(std::string_view data) {
        boost::system::error_code ec{};
        value_ = boost::json::parse(data, ec, &arena_);
        ok_ = !ec;
    }

    EventJson(const EventJson&) = delete;
    EventJson& operator=(const EventJson&) = delete;
    EventJson(EventJson&&) = delete;
    EventJson& operator=(EventJson&&) = delete;
    ~EventJson() = default;

    // The payload's top-level object, or nullptr when it is not valid JSON or not an object.
    [[nodiscard]] const boost::json::object* object() const {
        return ok_ ? value_.if_object() : nullptr;
    }

private:
    static constexpr std::size_t kArenaBytes = 8192;
    std::array<unsigned char, kArenaBytes> buffer_{};
    boost::json::monotonic_resource arena_{buffer_.data(), buffer_.size()};
    // Same resource as the parse, so assigning the parsed value moves it instead of copying.
    boost::json::value value_ = boost::json::value(boost::json::storage_ptr(&arena_));
    bool ok_ = false;
};

inline void malformed(std::string_view data, EventSink& out) {
    out.on_event(ProviderError{0, data});
}

[[nodiscard]] inline std::string_view effort(Reasoning reasoning) {
    switch (reasoning) {
    case Reasoning::low:
        return "low";
    case Reasoning::medium:
        return "medium";
    case Reasoning::high:
        return "high";
    case Reasoning::off:
        break;
    }
    return "";
}

[[nodiscard]] inline std::string data_url(const Image& image) {
    return "data:" + image.media_type + ";base64," + image.base64;
}

// The args exactly as the model sent them when they never parsed; else re-serialised.
[[nodiscard]] inline std::string args_text(const ToolCall& call) {
    return call.raw_args.empty() ? boost::json::serialize(call.args) : call.raw_args;
}

[[nodiscard]] inline net::Request
json_post(std::string url, const boost::json::value& body, std::vector<net::Header> headers) {
    headers.push_back({"content-type", "application/json"});
    headers.push_back({"accept", "text/event-stream"});
    // replay_unanswered: a stale pooled connection that drops the call before any byte is
    // retried once on a fresh one (the server never answered; a long tool phase idles the pool).
    return net::Request{.method = net::Method::post,
                        .url = std::move(url),
                        .headers = std::move(headers),
                        .body = boost::json::serialize(body),
                        .replay_unanswered = true};
}

[[nodiscard]] inline bool has_tool_history(const Request& request) {
    for (const auto& m : request.messages) {
        for (const auto& p : m.parts) {
            if (std::holds_alternative<ToolCall>(p) || std::holds_alternative<ToolResult>(p)) {
                return true;
            }
        }
    }
    return false;
}

// OpenRouter's `provider` object, in any format: the routing passed through, and
// require_parameters so it routes only to upstreams that honour tools and every parameter sent
// (contracts § 2).
inline void add_routing(boost::json::object& body, const Endpoint& endpoint) {
    if (!endpoint.quirks.require_parameters && endpoint.openrouter_routing.empty()) {
        return;
    }
    boost::json::object routing = endpoint.openrouter_routing;
    if (endpoint.quirks.require_parameters) {
        routing["require_parameters"] = true;
    }
    body["provider"] = std::move(routing);
}

// Request::deny_data_collection, for the one gateway that takes it, in any format.
inline void
add_data_policy(boost::json::object& body, const Endpoint& endpoint, const Request& request) {
    if (!request.deny_data_collection || host_of(endpoint.base_url) != "openrouter.ai") {
        return;
    }
    auto& routing = body["provider"];
    if (!routing.is_object()) {
        routing = boost::json::object{};
    }
    routing.as_object()["data_collection"] = "deny";
}

// Maps the error type or code a stream reports mid-body onto the status the router decides by.
// Only a server that is busy or broken stays 5xx (retried, then failed over); a type nobody
// listed is the request's fault, a 400 returned at once with the provider's own message.
[[nodiscard]] inline int status_for_error_type(std::string_view type) {
    struct Kind {
        std::string_view word;
        int status;
    };

    // First match wins: "insufficient_quota" is about money, not a rate limit.
    static constexpr std::array<Kind, 16> kKinds{{
        {.word = "overloaded", .status = 529},
        {.word = "billing", .status = 402},
        {.word = "credit", .status = 402},
        {.word = "insufficient_quota", .status = 402},
        {.word = "rate_limit", .status = 429},
        {.word = "too_large", .status = 413},
        {.word = "context_length", .status = 413},
        {.word = "not_found", .status = 404},
        {.word = "authentication", .status = 401},
        {.word = "invalid_api_key", .status = 401},
        {.word = "permission", .status = 403},
        {.word = "timeout", .status = 504},
        {.word = "unavailable", .status = 503},
        {.word = "api_error", .status = 500},
        {.word = "server_error", .status = 500},
        {.word = "internal", .status = 500},
    }};
    for (const auto& kind : kKinds) {
        if (type.find(kind.word) != std::string_view::npos) {
            return kind.status;
        }
    }
    return 400;
}

} // namespace lol::provider::detail
