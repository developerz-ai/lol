#pragma once

// Stream events every dialect decodes into (docs/idea/15-contracts.md § 2), and the assembler
// that folds them into one Message. Views in events point into the receive buffer or the
// decoder's per-event arena: valid only for the duration of the `on_event` call.

#include "lol/provider/message.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace lol::provider {

struct TextDelta {
    std::string_view text{};
};

// Thinking text and/or signature arrive in pieces; `redacted` marks an opaque block whose
// payload is carried in `signature`.
struct ThinkingDelta {
    std::string_view text{};
    std::string_view signature{};
    bool redacted = false;
};

struct ToolCallStart {
    std::string_view id{};
    std::string_view name{};
};

struct ToolCallArgsDelta {
    std::string_view id{};
    std::string_view json_fragment{};
};

struct ToolCallEnd {
    std::string_view id{};
};

struct Stop {
    StopReason reason = StopReason::end_turn;
};

// Usage readings are cumulative snapshots: a later non-zero field replaces an earlier one.
struct UsageEvent {
    Usage usage{};
};

struct ProviderError {
    int status = 0;
    std::string_view body{};
};

using StreamEvent = std::variant<TextDelta,
                                 ThinkingDelta,
                                 ToolCallStart,
                                 ToolCallArgsDelta,
                                 ToolCallEnd,
                                 Stop,
                                 UsageEvent,
                                 ProviderError>;

// True for events that carry model output (the "first byte" the retry rule keys on).
[[nodiscard]] bool is_output(const StreamEvent& event);

class EventSink {
public:
    EventSink() = default;
    EventSink(const EventSink&) = delete;
    EventSink& operator=(const EventSink&) = delete;
    EventSink(EventSink&&) = delete;
    EventSink& operator=(EventSink&&) = delete;
    virtual ~EventSink() = default;

    virtual void on_event(const StreamEvent& event) = 0;
};

// Folds events into an assistant Message: consecutive text (or thinking) deltas join one part,
// tool calls are keyed by id in start order, args are parsed once at ToolCallEnd.
class Assembler final : public EventSink {
public:
    void on_event(const StreamEvent& event) override;

    [[nodiscard]] bool stopped() const { return stopped_; }

    [[nodiscard]] bool failed() const { return failed_; }

    // Closes any tool call still open (some endpoints never send an explicit end) and hands
    // the message over; the assembler is empty afterwards.
    [[nodiscard]] Message take();

private:
    ToolCall* find_call(std::string_view id);
    void close_call(ToolCall& call, std::string& raw);

    Message message_{.role = Role::assistant};
    std::vector<std::string> pending_args_{}; // parallel to open_ids_
    std::vector<std::string> open_ids_{};
    bool stopped_ = false;
    bool failed_ = false;
};

// Forwards every event to two sinks: the caller's (UI) and the assembler.
class TeeSink final : public EventSink {
public:
    TeeSink(EventSink& first, EventSink& second) : first_(first), second_(second) {}

    void on_event(const StreamEvent& event) override {
        first_.on_event(event);
        second_.on_event(event);
    }

private:
    EventSink& first_;
    EventSink& second_;
};

// A sink that drops everything: for callers that only want the final Message.
class NullSink final : public EventSink {
public:
    void on_event(const StreamEvent& /*event*/) override {}
};

} // namespace lol::provider
