#pragma once
// PROVISIONAL, owned by slice 05 (provider): the stream interface from
// docs/plans/.../05-provider.md and docs/idea/15-contracts.md § 2. Replaced on rebase.

#include "lol/provider/message.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/object.hpp>

#include <expected>
#include <span>
#include <string>
#include <variant>

namespace lol::provider {

struct ToolDef {
    std::string name;
    std::string description;
    boost::json::object schema;
};

struct Request {
    std::string model;
    std::string system;
    std::span<const Message> messages;
    std::span<const ToolDef> tools;
    int max_tokens = 32000;
    std::string reasoning;
    std::string cache_key;
};

struct TextDelta {
    std::string text;
};

struct ThinkingDelta {
    std::string text;
};

struct ToolCallStart {
    std::string id;
    std::string name;
};

struct ToolCallArgsDelta {
    std::string id;
    std::string json_fragment;
};

struct ToolCallEnd {
    std::string id;
};

struct Stop {
    StopReason reason = StopReason::end_turn;
};

struct UsageEvent {
    Usage usage;
};

struct ProviderError {
    int status = 0;
    std::string body;
};

using StreamEvent = std::variant<TextDelta,
                                 ThinkingDelta,
                                 ToolCallStart,
                                 ToolCallArgsDelta,
                                 ToolCallEnd,
                                 Stop,
                                 UsageEvent,
                                 ProviderError>;

class EventSink {
public:
    virtual ~EventSink() = default;
    virtual void on_event(const StreamEvent& event) = 0;
};

class Provider {
public:
    virtual ~Provider() = default;
    // Streams one model turn; events go to `sink` as they arrive, the assembled message is the
    // result. Retries and failover happen inside (contracts § 2); an error here is final.
    virtual boost::asio::awaitable<std::expected<Message, ProviderError>>
    stream(const Request& request, EventSink& sink) = 0;
};

} // namespace lol::provider
