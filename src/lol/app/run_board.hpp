#pragma once

#include "lol/agent/ports.hpp"
#include "lol/app/eta.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/run_facts.hpp"
#include "lol/app/so_far.hpp"
#include "lol/app/tool_facts.hpp"
#include "lol/provider/message.hpp"
#include "lol/tools/state.hpp"
#include "lol/ui/checklist.hpp"
#include "lol/ui/panel.hpp"
#include "lol/ui/pulse.hpp"
#include "lol/ui/report.hpp"
#include "lol/ui/status.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

// What is known about the run in flight, gathered from the agents' events: the one source of the
// status line, the flight map, the agent rows, the pulse's state, the title and the done report.
// It holds facts only (what a tool, a provider or the judge said); what it does not know stays
// unset. Any thread.
class RunBoard final : public agent::Observer {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;
    // The price of a usage on a model ref, when the catalog knows it.
    using Price = std::function<std::optional<double>(std::string_view model_ref,
                                                      const provider::Usage& usage)>;
    // The context window of a model ref in tokens, when the catalog knows it; 0 = unknown.
    using Window = std::function<std::int64_t(std::string_view model_ref)>;

    // `facts` says how far the run's plan is; it hears of an event before the board does.
    RunBoard(
        std::shared_ptr<const RunFacts> facts, Price price, Window window, Clock clock = [] {
            return std::chrono::steady_clock::now();
        });

    // A new run: the last one's facts go. `command` is `feature`, `planx`, … or empty for a plain
    // goal. `spent` is the session's total before it. One that goes on after a stop used `earlier`:
    // its report counts that in, while view() and rows() are of what this lol sees of it.
    void begin(std::string goal,
               std::string_view command,
               const Ledger::Totals& spent,
               Earlier earlier = {});
    // The run goes on after a pause: its facts and its time stay.
    void go_on();
    // A round of picks at the start of the run, added to the earlier ones, for the report.
    void decide(std::vector<std::string> lines);
    // The checklist main already has when a run starts.
    void seed_todo(const std::vector<tools::TodoItem>& items);
    // The todo list by PR, with what each PR and item still waits for (10-ui § Checklist).
    [[nodiscard]] std::vector<ui::CheckGroup> checklist() const;
    // True once after the list was made, and once after a PR of it was finished: then it is
    // printed.
    [[nodiscard]] bool take_checklist_news();
    // The run stopped or paused: its clock stops.
    void stop();

    // The running totals are the session's; everything else is this run's.
    // `compact_at`: the context size main compacts at, for the `ctx ↻` mark just before it.
    [[nodiscard]] ui::RunView view(const Ledger::Totals& spent,
                                   std::optional<std::int64_t> compact_at);
    // Subagents in the order they started; with `main`, the main agent first (the Ctrl-T table).
    [[nodiscard]] std::vector<ui::AgentRow> rows(bool main = false) const;
    [[nodiscard]] ui::PulseSnapshot pulse_state() const;
    // How long the open items take at the pace of the finished ones; unset without evidence.
    [[nodiscard]] std::optional<std::chrono::seconds> pace() const;
    // The pulse's estimate, ± `range`, stands in for the pace until its time is up.
    void set_eta(std::chrono::seconds eta, std::optional<std::chrono::seconds> range = {});
    // The done report: what this run used, changed, checked and left open.
    [[nodiscard]] ui::Report report(std::string outcome, const Ledger::Totals& spent) const;
    // The last tool calls, newest last (Ctrl-O).
    [[nodiscard]] std::vector<ui::ToolLine> recent() const;
    // Out of fuel until then; unset when the time has passed or nothing is parked.
    [[nodiscard]] std::optional<std::chrono::system_clock::time_point> parked_until() const;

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
    void on_text(std::string_view agent, std::string_view delta) override;
    void on_restart(std::string_view agent) override;
    void on_compact(std::string_view agent, std::int64_t before, std::int64_t after) override;
    void on_park(std::chrono::system_clock::time_point until) override;
    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point since,
                 std::string_view why) override;
    void on_wait_over(std::string_view provider, bool answered) override;

private:
    using TimePoint = std::chrono::steady_clock::time_point;

    struct Agent {
        ui::AgentRow row;
        TimePoint started;
        bool unpriced = false; // a reply of unknown cost: a sum without it would mislead
        // The reply in flight, for its output speed: when it was asked for (the agent's start or
        // its last tool result), and its first text delta. A reply of tool calls only streams no
        // text: it is timed from the ask, its wait for the first token counted.
        TimePoint asked;
        std::optional<TimePoint> streaming;
    };

    // All of one run; begin() starts over with a fresh one.
    struct Run {
        std::vector<std::string> decided;
        std::string goal;
        std::string command;
        Ledger::Totals before{};
        std::vector<Agent> agents; // main first
        std::vector<tools::TodoItem> todo;
        TimePoint todo_at{}; // when main last sent it, and what it called since
        int calls_since = 0;
        bool todo_news = false; // made, or a PR of it finished, since it was last printed
        std::vector<std::pair<std::string, std::chrono::seconds>> finished; // items, with time
        Eta eta;
        ui::CostProjection projection;
        std::vector<std::string> done_when;
        std::vector<std::string> gaps;
        bool met = false;
        Earlier earlier;
        bool spec = false;             // wrote docs/idea/
        std::int64_t main_context = 0; // tokens main's last request carried
    };

    [[nodiscard]] std::chrono::seconds elapsed_locked() const;
    [[nodiscard]] std::optional<std::chrono::system_clock::time_point> parked_locked() const;
    [[nodiscard]] std::vector<ui::Stage> stages_locked() const;
    // Done and all of them; {0, 0} of a list that is old.
    [[nodiscard]] std::pair<int, int> progress_locked() const;
    [[nodiscard]] std::pair<int, int> counted_locked() const; // as the list says
    [[nodiscard]] std::uint64_t subs_tokens_locked() const;
    Agent& agent_locked(std::string_view name);
    void set_todo_locked(const provider::ToolCall& call);
    // main worked on for long without a word on its list: nobody knows what of it is done. Not
    // so while it waits for its workers, or for one long command.
    [[nodiscard]] bool todo_is_old_locked() const;
    [[nodiscard]] std::vector<ui::PrState> prs() const;
    void forget_calls_locked(std::string_view agent);

    std::shared_ptr<const RunFacts> facts_;
    Price price_;
    Window window_;
    Clock clock_;
    mutable std::mutex mutex_;
    Run run_;
    std::chrono::seconds before_pause_{};
    std::optional<TimePoint> since_; // unset: the clock stands still
    std::map<std::pair<std::string, std::string>, provider::ToolCall> calls_; // by agent, call id
    std::deque<ui::ToolLine> recent_;
    std::optional<std::chrono::system_clock::time_point> parked_;
    std::map<std::string, std::string, std::less<>> down_; // provider → "openrouter since 14:05"
};

// `report` with every text in it scrubbed. Before it is drawn: a row that ends in the middle of a
// key leaves two halves that nobody knows for one.
[[nodiscard]] ui::Report scrubbed(ui::Report report,
                                  const std::function<std::string(std::string_view)>& scrub);

} // namespace lol::app
