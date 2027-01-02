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

// Those neither merged nor closed.
[[nodiscard]] int open_prs(const std::vector<ui::PrState>& prs);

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

    // What the catalog knows of a model ref: its context window in tokens (0 = unknown), and whose
    // accounts serve it behind a gateway (ui::served_by; empty: no gateway, or it does not say).
    struct Served {
        std::int64_t window = 0;
        std::string by{};
    };

    using About = std::function<Served(std::string_view model_ref)>;

    // `facts` says how far the run's plan is; it hears of an event before the board does.
    RunBoard(
        std::shared_ptr<const RunFacts> facts, Price price, About about, Clock clock = [] {
            return std::chrono::steady_clock::now();
        });

    // A new run: the last one's facts go. `command` is `goal`, `feature`, … or empty when the user
    // typed none. `spent` is this lol's total before it. One that goes on after a stop used
    // `earlier`, which its report and its time count in; an agent's row has only the tokens it used
    // since. `plain`: no run but a plain line, which has no end that an ETA or a map could show.
    void begin(std::string goal,
               std::string_view command,
               const Ledger::Totals& spent,
               Earlier earlier = {},
               bool plain = false);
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

    // For people: the tokens and cost are the session's, the time and all else the run's, in every
    // lol that worked on them.
    // `compact_at`: the context size main compacts at, for the `ctx ↻` mark just before it.
    [[nodiscard]] ui::RunView whole_view(const Ledger& ledger,
                                         std::optional<std::int64_t> compact_at);
    // For programs (`status` in --json, the link): `spent` and the time are this lol's alone.
    [[nodiscard]] ui::RunView view(const Ledger::Totals& spent,
                                   std::optional<std::int64_t> compact_at);
    // How long this lol has worked on the run: what a pulse is due by.
    [[nodiscard]] std::chrono::seconds elapsed() const;
    // Subagents in the order they started; with `main`, the main agent first. The action of one at
    // work is what it does now and `step` for how long: its longest call in flight, else
    // `thinking` until a reply's first word, `writing` until its last, and then what it waits for.
    [[nodiscard]] std::vector<ui::AgentRow> rows(bool main = false) const;
    [[nodiscard]] ui::PulseSnapshot pulse_state() const;
    // How long the open items take at the pace of the finished ones; unset without evidence.
    [[nodiscard]] std::optional<std::chrono::seconds> pace() const;
    // The pulse's estimate, ± `range`, stands in for the pace until its time is up.
    void set_eta(std::chrono::seconds eta, std::optional<std::chrono::seconds> range = {});
    // The done report: what this run used, changed, checked and left open.
    [[nodiscard]] ui::Report report(std::string outcome, const Ledger::Totals& spent) const;
    // Its pull requests, those in other repos too, as its report has them.
    [[nodiscard]] std::vector<ui::PrOutcome> pull_requests() const;
    [[nodiscard]] int prs_open() const;
    // The checklist as main last sent it.
    [[nodiscard]] std::vector<tools::TodoItem> todo() const;
    // The last tool calls, newest last (Ctrl-O).
    [[nodiscard]] std::vector<ui::ToolLine> recent() const;

    void on_tool(std::string_view agent, const provider::ToolCall& call) override;
    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override;
    void on_agent(std::string_view name,
                  std::string_view role,
                  agent::AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& files) override;
    void
    on_usage(std::string_view agent, std::string_view model, const provider::Usage& usage) override;
    void on_judging(std::string_view model) override;
    void on_judge(const agent::Verdict& verdict) override;
    void on_mail(std::string_view from, std::string_view to, std::string_view text) override;
    void on_text(std::string_view agent, std::string_view delta) override;
    void on_ask(std::string_view agent, std::string_view model) override;
    void on_restart(std::string_view agent) override;
    void on_compact(std::string_view agent, std::int64_t before, std::int64_t after) override;
    void on_park(const provider::Park& park) override;
    void on_unpark() override;
    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point since,
                 std::string_view why) override;
    void on_wait_over(std::string_view provider, bool answered) override;

private:
    using TimePoint = std::chrono::steady_clock::time_point;

    struct Agent {
        ui::AgentRow row; // its action is its last call, until it ends
        TimePoint started;
        bool unpriced = false; // a reply of unknown cost: a sum without it would mislead
        // The reply in flight, for its output speed: when it was asked for (the agent's start or
        // its last tool result), and its first text delta. A reply of tool calls only streams no
        // text: it is timed from the ask, its wait for the first token counted.
        TimePoint asked;
        std::optional<TimePoint> streaming;
        // When its last reply was whole. Its calls follow at once; without any, its turn is over.
        std::optional<TimePoint> replied;
        // What it left running last, for its row: `a command`, `main's checks`; empty: nothing. No
        // event says when that ends.
        std::string left{};
        bool judged = false; // main's: the judge has its work now
        std::string judge{}; // and that is its model
        std::string asks;    // the model it asks first; its row's is the one that answered last
    };

    struct Call {
        provider::ToolCall call;
        TimePoint since;
    };

    // What an agent does now, and since when.
    struct Doing {
        std::string what;
        TimePoint since;
        bool calls = false; // a tool of its own runs: that needs no provider
        bool waits = false; // for its agents, a command or a merge's checks
    };

    // All of one run; begin() starts over with a fresh one.
    struct Run {
        std::vector<std::string> decided;
        std::string goal;
        std::string command;
        bool plain = false;
        Ledger::Totals before{};
        std::vector<Agent> agents; // main first
        std::vector<tools::TodoItem> todo;
        std::map<int, std::string> pr_titles; // of those opened with pr_write
        TimePoint todo_at{};                  // when main last sent it, and what it called since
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

    // `spent` is this lol's, `shown` what the view says was spent.
    [[nodiscard]] ui::RunView view_locked(const Ledger::Totals& spent,
                                          const Ledger::Totals& shown,
                                          std::optional<std::int64_t> compact_at);
    // What the run used, and how long it worked, in every lol. `spent` is this lol's.
    [[nodiscard]] Ledger::Totals used_locked(const Ledger::Totals& spent) const;
    [[nodiscard]] std::chrono::seconds worked_locked() const;
    [[nodiscard]] std::chrono::seconds elapsed_locked() const; // in this lol
    // Until when this model is out of fuel; unset once the time has passed.
    [[nodiscard]] std::optional<std::chrono::system_clock::time_point>
    parked_locked(std::string_view model) const;
    // When the first of them is back that somebody asks now: an agent, or the judge, who has no
    // row.
    [[nodiscard]] std::optional<std::chrono::system_clock::time_point> resumes_locked() const;
    [[nodiscard]] std::vector<ui::Stage> stages_locked() const;
    // Done and all of them; {0, 0} of a list that is old.
    [[nodiscard]] std::pair<int, int> progress_locked() const;
    [[nodiscard]] std::pair<int, int> counted_locked() const; // as the list says
    [[nodiscard]] std::uint64_t subs_tokens_locked() const;
    Agent* find_locked(std::string_view name);
    Agent& agent_locked(std::string_view name);
    // Its next reply is asked for now.
    void asks_locked(Agent& agent) const;
    [[nodiscard]] Doing doing_locked(const Agent& agent) const;
    // Out of fuel, or its provider is down: what its row says instead. Empty: it goes on.
    [[nodiscard]] std::string held_up_locked(const Agent& agent, const Doing& now) const;
    void set_todo_locked(const provider::ToolCall& call);
    // main worked on for long without a word on its list: nobody knows what of it is done. Not
    // so while it waits for its workers, or for one long command.
    [[nodiscard]] bool todo_is_old_locked() const;
    [[nodiscard]] std::vector<ui::PrState> prs() const;
    [[nodiscard]] std::vector<ui::PrOutcome> pull_requests_locked() const;
    void forget_calls_locked(std::string_view agent);

    std::shared_ptr<const RunFacts> facts_;
    Price price_;
    About about_;
    Clock clock_;
    mutable std::mutex mutex_;
    Run run_;
    std::chrono::seconds before_pause_{};
    std::optional<TimePoint> since_;                            // unset: the clock stands still
    std::map<std::pair<std::string, std::string>, Call> calls_; // by agent, call id
    std::deque<ui::ToolLine> recent_;
    std::map<std::string, std::chrono::system_clock::time_point, std::less<>> parked_; // by model
    std::map<std::string, std::string, std::less<>> down_; // provider → "openrouter since 14:05"
};

// `report` with every text in it scrubbed. Before it is drawn: a row that ends in the middle of a
// key leaves two halves that nobody knows for one.
[[nodiscard]] ui::Report scrubbed(ui::Report report,
                                  const std::function<std::string(std::string_view)>& scrub);

} // namespace lol::app
