#pragma once

#include "lol/app/redact.hpp"
#include "lol/provider/error.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace boost::json {
class array;
class object;
class value;
} // namespace boost::json

namespace lol::tools {
struct HeavyWait;
} // namespace lol::tools

namespace lol::ui {
struct PrOutcome;
struct Pulse;
struct PulseSnapshot;
struct Report;
struct RunView;
} // namespace lol::ui

namespace lol::app {

// The `lol -p --json` stream (contracts § 6): one JSON object per line on stdout, flushed per
// line so a script sees each event as it happens. Every string passes through `scrub` (the
// key scrubber) before it is written, object keys included. LinkEvents adds what only a link has.
class JsonEvents {
public:
    using Scrub = app::Scrub;
    // False when the line could not be written whole (a full disk, a closed pipe).
    using Write = std::function<bool(std::string_view)>;

    struct Staff {
        std::string main;
        std::vector<std::string> worker;
        std::string explore;
        std::string judge;
        std::string plan{};
    };

    struct Usage {
        std::string agent;
        std::string model;
        std::int64_t in = 0;
        std::int64_t out = 0;
        std::int64_t cache_read = 0;
        std::int64_t cache_write = 0;
        std::optional<double> cost_usd{}; // null when unpriced: never a fake 0
        bool cost_estimated = false;      // the numbers are lol's own count, or a price is
    };

    struct Status {
        std::int64_t tokens = 0;
        std::int64_t tokens_subs = 0;
        std::optional<double> cost_usd{};
        bool cost_estimated = false; // part of it is lol's own count: a reply cut off or stopped
        std::optional<std::int64_t> eta_s{};
        std::optional<std::int64_t> eta_range_s{}; // ±
        int prs_merged = 0;
        int prs_opened = 0;
        int done_items = 0;
        int total_items = 0;

        bool operator==(const Status&) const = default;
    };

    struct Pulse {
        std::vector<std::string> done;
        std::vector<std::string> now;
        std::vector<std::string> next;
        std::optional<std::int64_t> eta_s{};
        std::optional<std::int64_t> eta_range_s{};
        int prs_merged = 0;
        int prs_open = 0;
    };

    struct Question {
        std::string q;
        std::vector<std::string> options; // the recommended one first
        std::string why{};

        bool operator==(const Question&) const = default;
    };

    // `stamped`: each event has the time it was written, `at` in Unix milliseconds.
    JsonEvents(Write write, Scrub scrub, bool stamped = false);

    void session(std::string_view id, const Staff& staff);
    void text(std::string_view agent, std::string_view delta);
    void tool(std::string_view agent,
              std::string_view id,
              std::string_view name,
              const boost::json::value& args);
    void
    tool_result(std::string_view agent, std::string_view id, bool ok, std::string_view summary);
    void agent(std::string_view id,
               std::string_view role,
               bool done,
               const std::vector<std::string>& files,
               std::string_view model);
    void usage(const Usage& u);
    void status(const Status& s);
    void pulse(const Pulse& p);
    void judge(bool met, const std::vector<std::string>& gaps, bool waits = false);
    // Nothing runs until `until` (RFC 3339, UTC): every account is out of fuel.
    void park(const provider::Park& park);
    // The provider is down and the run waits for it, until wait_over.
    void wait(std::string_view provider,
              std::chrono::system_clock::time_point since,
              std::string_view why);
    void wait_over(std::string_view provider, bool answered);
    // The agent's command waits for a slot of the heavy queue, until queue_over.
    void queue(std::string_view agent, std::string_view command, const tools::HeavyWait& wait);
    void queue_over(std::string_view agent, std::string_view command);
    // The agent's reply is asked again: its text since its last other event is void.
    void restart(std::string_view agent);
    // A compaction of `agent`'s context: its tokens before and after.
    void compact(std::string_view agent, std::int64_t before, std::int64_t after);
    void notice(std::string_view text);
    // The run stopped to ask (exit 4): the questions, and the command that answers them.
    void ask(const std::vector<Question>& questions, std::string_view continue_with);
    // `continue_with`: the command that goes on, when the run left work undone; empty otherwise.
    // `measured`: what lol saw of the whole run, also from before a resume; null before it began.
    void done(int exit,
              std::string_view report,
              std::string_view continue_with = {},
              const ui::Report* measured = nullptr);

    // An event could not be written: the consumer missed part of the stream, so the run must
    // not report success.
    [[nodiscard]] bool failed() const noexcept { return failed_; }

protected:
    void emit(boost::json::object&& event);
    [[nodiscard]] std::string clean(std::string_view s) const;
    [[nodiscard]] boost::json::array strings(const std::vector<std::string>& items) const;
    [[nodiscard]] boost::json::array questions_of(const std::vector<Question>& questions) const;
    [[nodiscard]] boost::json::array prs_of(const std::vector<ui::PrOutcome>& prs) const;
    // `done.measured`.
    [[nodiscard]] boost::json::object measured_of(const ui::Report& report) const;

private:
    Write write_;
    Scrub scrub_;
    bool stamped_ = false;
    bool failed_ = false;
};

// The numbers of the run on the board, and a pulse written from `state`, as their events have them.
[[nodiscard]] JsonEvents::Status status_of(const ui::RunView& view);
[[nodiscard]] JsonEvents::Pulse pulse_of(const ui::Pulse& pulse, const ui::PulseSnapshot& state);

} // namespace lol::app
