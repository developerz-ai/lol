#pragma once

// Stream events every dialect decodes into (docs/idea/15-contracts.md § 2), and the assembler
// that folds them into one Message. Views in events point into the receive buffer or the
// decoder's per-event arena: valid only for the duration of the `on_event` call.

#include "lol/provider/message.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace lol::provider {

struct TextDelta {
    std::string_view text{};
    std::string_view phase{}; // Text::phase, the same on every piece of one text
};

// Thinking text and/or signature arrive in pieces; `redacted` marks an opaque block whose
// payload is carried in `signature`. `block_start` marks the first piece of a new block, so two
// adjacent blocks keep their own signatures and payloads. A signature alone, after the answer
// began, belongs to the thinking before it.
struct ThinkingDelta {
    std::string_view text{};
    std::string_view signature{};
    bool redacted = false;
    bool block_start = false;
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
    // Of a refusal, where the server says them: its category ("cyber", "content_filter") and the
    // sentence meant for the user.
    std::string_view category{};
    std::string_view said{};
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

// True for events that carry model output (the "first byte" the retry rule keys on): non-empty
// text, thinking or argument pieces, and tool call starts.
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

    // The reply was cut off and is asked again: what came of it so far is void.
    virtual void on_restart() {}
};

// Folds events into an assistant Message: consecutive text (or same-block thinking) deltas join
// one part, tool calls are keyed by id in start order, args are parsed once at ToolCallEnd.
class Assembler final : public EventSink {
public:
    void on_event(const StreamEvent& event) override;

    [[nodiscard]] bool stopped() const { return stopped_; }

    [[nodiscard]] bool failed() const { return failed_; }

    // What the provider has reported of the reply so far.
    [[nodiscard]] const Usage& usage() const { return message_.usage; }

    // Closes any tool call still open (some endpoints never send an explicit end) and hands
    // the message over; the assembler is empty afterwards.
    [[nodiscard]] Message take();

private:
    struct Call {
        std::size_t part = 0; // index into message_.parts
        std::string args{};   // fragments until ToolCallEnd
        bool open = true;
    };

    struct IdHash {
        using is_transparent = void;

        std::size_t operator()(std::string_view id) const noexcept {
            return std::hash<std::string_view>{}(id);
        }
    };

    void close_call(Call& call);

    Message message_{.role = Role::assistant};
    std::unordered_map<std::string, Call, IdHash, std::equal_to<>> calls_{};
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

// Forwards every event, and calls `began` once, before the first one that is_output().
class FirstOutput final : public EventSink {
public:
    FirstOutput(EventSink& out, std::function<void()> began)
        : out_(out), began_(std::move(began)) {}

    void on_event(const StreamEvent& event) override {
        if (is_output(event)) {
            begin();
        }
        out_.on_event(event);
    }

    void on_restart() override { out_.on_restart(); }

    // For a reply that is whole and had no output. Nothing when it has begun.
    void begin() {
        if (const auto began = std::exchange(began_, {})) {
            began();
        }
    }

private:
    EventSink& out_;
    std::function<void()> began_;
};

// A sink that drops everything: for callers that only want the final Message.
class NullSink final : public EventSink {
public:
    void on_event(const StreamEvent& /*event*/) override {}
};

} // namespace lol::provider
