#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/json_events.hpp"
#include "lol/config/scrub.hpp"
#include "lol/provider/catalog.hpp"
#include "lol/provider/router.hpp"
#include "lol/store/usage.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lol::app {

// One observer seen by the agent, many behind it (the --json stream, the UI). Nothing configured as
// a key passes: every text is scrubbed here, once, for all of them; a key split across text deltas
// is caught by holding back the few bytes that may start one until the agent's next event.
class Fanout final : public agent::Observer {
public:
    void add(agent::Observer& o) { sinks_.push_back(&o); }

    // Before the first event, and again when a key was renewed.
    void scrub_with(const config::Scrubber& scrubber) { scrubber_ = &scrubber; }

    // `agent`'s reply ended: its text still held back goes out.
    void finish_text(std::string_view agent);

    void on_text(std::string_view agent, std::string_view delta) override;
    void on_lines_below(std::string_view text) override;
    void on_tool(std::string_view agent, const provider::ToolCall& call) override;
    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override;
    void on_agent(std::string_view name,
                  std::string_view role,
                  agent::AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& files) override;
    void
    on_usage(std::string_view agent, std::string_view model, const provider::Usage& usage) override;
    void on_judge(const agent::Verdict& verdict) override;
    void on_mail(std::string_view from, std::string_view to, std::string_view text) override;
    void on_compact(std::string_view agent, std::int64_t before, std::int64_t after) override;
    void on_park(const provider::Park& park) override;
    void on_unpark() override;
    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point since,
                 std::string_view why) override;
    void on_wait_over(std::string_view provider, bool answered) override;
    void on_queue(std::string_view agent,
                  std::string_view command,
                  const tools::HeavyWait& wait,
                  bool waits) override;
    void on_judging(std::string_view model) override;
    void on_ask(std::string_view agent, std::string_view model) override;
    void on_restart(std::string_view agent) override;
    void on_notice(std::string_view text) override;
    // For all but `one`, which may be null.
    void notice_except(const agent::Observer* one, std::string_view text);

private:
    [[nodiscard]] std::string clean(std::string_view text) const;
    void send_text(std::string_view agent, std::string_view text);

    std::atomic<const config::Scrubber*> scrubber_{nullptr};
    std::vector<agent::Observer*> sinks_;
    std::mutex mutex_; // guards held_: agents stream from their own strands

    // An agent's open text: what may be the start of a key, and of an escape code.
    struct Held {
        config::ScrubStream keys;
        std::string code;
    };

    std::map<std::string, Held, std::less<>> held_;
};

// Tokens and money of a session in this lol. Fed by the router (cost, known only there) and checked
// against --max-cost: crossing it calls `over_budget` once (the app cancels the run, exit 3).
class Ledger final : public provider::RouterListener {
public:
    struct Totals {
        std::int64_t tokens = 0;
        // Null until something was spent, and once the cost of any reply is unknown: a sum that
        // leaves one out would pass for the whole.
        std::optional<double> cost_usd;
        bool estimated = false; // part of it is lol's own count: a reply cut off or stopped

        // Without a cost when either has tokens of an unknown price.
        friend Totals operator+(const Totals& a, const Totals& b);
    };

    using OverBudget = std::function<void(double spent)>;
    using Record = std::function<void(const provider::UsageRecord&)>;

    using Parked = std::function<void(const provider::Park& park)>;

    Ledger(std::optional<double> max_cost_usd,
           OverBudget over_budget,
           Record record,
           Parked parked = {});

    void on_usage(const provider::UsageRecord& record) override;
    void on_park(const provider::Park& park) override;
    void on_failover(const provider::Error& error, const provider::Target& next) override;

    // A park for the same reset is told again: the user wants to know how their try went.
    void unpark();

    // `heard` gets every record from now on, with what one call cost, besides `record`.
    void tell(Record heard);

    // The session is taken up again: what it used in the lols before this one.
    void resume(Totals before);

    // Of this lol alone: what --max-cost goes by, and what programs read (15-contracts § 6).
    [[nodiscard]] Totals totals() const;
    // Of the session, in every lol that worked on it: what people are shown.
    [[nodiscard]] Totals session() const;

    // A run starts: by_model() counts from here, and from what a run that goes on used `earlier`,
    // `estimated` when part of that is lol's own count (nobody knows of which model).
    void begin_run(std::span<const store::UsageTotal> earlier = {}, bool estimated = false);
    // Part of what this run cost is lol's own count.
    [[nodiscard]] bool run_estimated() const;
    // `models: glm-5.4 $0.41 · claude-fable-5.2 $0.62 · 1 failover`, the dearest first; empty when
    // the run so far used one model and never failed over. A model whose cost is unknown shows
    // its tokens.
    [[nodiscard]] std::string by_model() const;

    // What --max-cost still allows; nullopt without a cap. It goes by what the cap counts, which
    // is more than `cost_usd` says when a price is missing.
    [[nodiscard]] std::optional<double> left_usd() const;

    [[nodiscard]] bool over_budget() const { return tripped_; }

private:
    std::optional<double> max_cost_usd_;
    OverBudget over_budget_;
    Record record_;
    Record heard_;
    Parked parked_;
    mutable std::mutex mutex_;
    static void add(Totals& totals, bool& unpriced, const provider::UsageRecord& record);

    struct PerModel {
        Totals totals;
        bool unpriced = false;
    };

    Totals before_; // the session's, in earlier lols
    Totals totals_;
    std::map<std::string, PerModel> run_; // by model id
    std::size_t failovers_ = 0;           // in this run
    bool unpriced_ = false;               // some reply had no known cost
    double ceiling_usd_ = 0;              // what the cap compares with
    // Model → until when: said once, not by every agent that parks.
    std::map<std::string, provider::SystemTime, std::less<>> parked_until_;
    std::atomic<bool> tripped_{false};
};

// Writes all of `text` to `fd`, however slowly its reader takes it: a pipe or file lol was given
// may be non-blocking, or full for a while. One call at a time, whatever the fd. False: some of it
// could not be written. Once `stop_fd` of give_up_after is readable, a reader that takes nothing
// for two seconds is given up: from then on every write to it fails at once, if it is stdout or
// stderr.
[[nodiscard]] bool write_all(int fd, std::string_view text) noexcept;

// Readable once a signal stopped lol; -1: nothing can. Read by every write_all, in any thread.
void give_up_after(int stop_fd) noexcept;

// Writes `text` to stderr in one piece. A stderr that takes nothing (its reader is gone, a full
// disk) is no reason to end a run, so nothing is thrown, as std::print would.
void tell_stderr(std::string_view text) noexcept;

// stdout is a pipe nobody reads any more (`lol -p x | head -1`): its end is the reader's choice,
// so lol stops quietly with kClosedPipe instead of an error.
[[nodiscard]] bool stdout_widowed() noexcept;

// Text a model, a provider or a tool wrote, for `fd`: on a terminal made safe to print (no escape
// sequence retitles the window or rewrites the screen, 10-ui.md); to a pipe or file byte for byte.
[[nodiscard]] std::string for_fd(int fd, std::string_view text);

// When a wait is over, for a glance: `14:05`, and with how long that is once it is an hour away:
// `18:05 (3h10m)`, `tomorrow 14:13 (16h02m)`, `Dec 29 14:13 (8d01h)`.
[[nodiscard]] std::string until_text(std::chrono::system_clock::time_point until,
                                     std::chrono::system_clock::time_point now);

// `work.router/glm-5.4 is out of fuel until 14:05: team plan`, the accounts where they are known.
[[nodiscard]] std::string out_of_fuel(const provider::Park& park,
                                      std::chrono::system_clock::time_point now);

// "`make test` waits for a heavy slot: `bin/check` in api has it, 2 more wait before it".
[[nodiscard]] std::string queue_line(std::string_view command, const tools::HeavyWait& wait);

// `lol -p` on stderr: why the run stands still, and what the user should know. stdout stays the
// report's, or the --json stream's.
class StderrObserver final : public agent::Observer {
public:
    void on_park(const provider::Park& park) override;
    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point since,
                 std::string_view why) override;
    void on_wait_over(std::string_view provider, bool answered) override;
    void on_queue(std::string_view agent,
                  std::string_view command,
                  const tools::HeavyWait& wait,
                  bool waits) override;
    void on_notice(std::string_view text) override;
};

// `lol -p --json`: agent events as contracts § 6 lines.
class JsonObserver final : public agent::Observer {
public:
    explicit JsonObserver(JsonEvents& events) : events_(events) {}

    // One model call's bill, from the ledger: each becomes one `usage` event, so they add up to
    // the ledger's total. An agent's waits until on_usage says whether it was a reply of its own.
    void on_spent(const provider::UsageRecord& record);
    // The agents are done: the bills still waiting were no reply, and go out as lol's own.
    void settle();

    void on_text(std::string_view agent, std::string_view delta) override;
    void on_tool(std::string_view agent, const provider::ToolCall& call) override;
    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override;
    void on_agent(std::string_view name,
                  std::string_view role,
                  agent::AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& files) override;
    void
    on_usage(std::string_view agent, std::string_view model, const provider::Usage& usage) override;
    void on_judge(const agent::Verdict& verdict) override;
    void on_compact(std::string_view agent, std::int64_t before, std::int64_t after) override;
    void on_park(const provider::Park& park) override;
    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point since,
                 std::string_view why) override;
    void on_wait_over(std::string_view provider, bool answered) override;
    void on_queue(std::string_view agent,
                  std::string_view command,
                  const tools::HeavyWait& wait,
                  bool waits) override;
    void on_restart(std::string_view agent) override;
    void on_notice(std::string_view text) override;

    // The run's numbers and its pulse, between the agents' events.
    void status(const JsonEvents::Status& status);
    void pulse(const JsonEvents::Pulse& pulse);

private:
    // The bills of `agent` that no reply claimed: a summary, a reply cut off or stopped.
    void own_locked(std::string_view agent);
    void usage_locked(std::string_view agent,
                      std::string_view model,
                      const provider::UsageRecord& record);

    std::mutex mutex_; // one line at a time from any thread
    JsonEvents& events_;
    std::map<std::string, std::vector<provider::UsageRecord>, std::less<>>
        waiting_; // by agent, none empty
};

} // namespace lol::app
