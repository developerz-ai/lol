#include "lol/app/run_board.hpp"

#include "lol/agent/judge.hpp"
#include "lol/app/pr_acts.hpp"
#include "lol/tools/todo_list.hpp"
#include "lol/ui/format.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <numeric>

namespace lol::app {

namespace {

constexpr std::size_t kRecentMax = 10;           // tool lines kept for Ctrl-O and the pulse
constexpr std::size_t kOutputKept = 64UZ * 1024; // of one tool's output, for Ctrl-O
constexpr std::size_t kFilesNamed = 5;           // in the done report; the rest are counted
constexpr std::string_view kMain = "main";

std::uint64_t unsigned_of(std::int64_t n) {
    return static_cast<std::uint64_t>(std::max<std::int64_t>(n, 0));
}

// `bash make test`
std::string text_of(const provider::ToolCall& call) {
    const auto what = call_summary(call);
    return call.name + (what.empty() ? "" : " " + what);
}

// It goes on in the background: a command that has no exit code yet, a `pr` that waits.
bool left_running(const provider::ToolCall& call, const provider::ToolResult& result) {
    return !result.is_error && ((call.name == "bash" && !agent::bash_exit_code(result.content)) ||
                                (call.name == "pr" && result.content.starts_with("task ")));
}

// The branch whose checks lol watches after this merge: `lol watches what 04af8fc runs on main now`
// (tools/forge/wait.cpp). Empty: none.
std::string_view watched_branch(const provider::ToolCall& call,
                                const provider::ToolResult& result) {
    constexpr std::string_view kRunsOn = " runs on ";
    const std::string_view text = result.content;
    const auto line = text.rfind("\nlol watches what ");
    const auto on = line == text.npos ? line : text.find(kRunsOn, line);
    if (call.name != "pr_write" || result.is_error || on == text.npos) {
        return {};
    }
    const auto branch = text.substr(on + kRunsOn.size());
    return branch.substr(0, branch.find(' '));
}

int merged_of(const std::vector<ui::PrState>& prs) {
    return static_cast<int>(
        std::ranges::count_if(prs, [](const auto& pr) { return pr.state == "merged"; }));
}

} // namespace

int open_prs(const std::vector<ui::PrState>& prs) {
    return static_cast<int>(std::ranges::count_if(
        prs, [](const auto& pr) { return pr.state != "merged" && pr.state != "closed"; }));
}

RunBoard::RunBoard(std::shared_ptr<const RunFacts> facts, Price price, About about, Clock clock)
    : facts_(std::move(facts))
    , price_(std::move(price))
    , about_(std::move(about))
    , clock_(std::move(clock)) {
}

void RunBoard::begin(std::string goal,
                     std::string_view command,
                     const Ledger::Totals& spent,
                     Earlier earlier,
                     bool plain) {
    const std::scoped_lock lock(mutex_);
    // A background agent still at work goes on into this run, which counts what it uses from here.
    std::vector<Agent> live;
    for (auto& a : run_.agents) {
        if (a.row.name != kMain && a.row.state == ui::AgentState::working) {
            a.row.tokens = a.row.tokens_in = a.row.tokens_out = a.row.tokens_cached = 0;
            a.row.cost_usd.reset();
            a.unpriced = false;
            live.push_back(std::move(a));
        }
    }
    run_ = Run{};
    run_.goal = std::move(goal);
    run_.command = command;
    run_.plain = plain;
    run_.before = spent;
    run_.earlier = std::move(earlier);
    before_pause_ = {};
    since_ = clock_();
    (void)agent_locked(kMain);
    std::ranges::move(live, std::back_inserter(run_.agents));
}

void RunBoard::go_on() {
    const std::scoped_lock lock(mutex_);
    if (!since_) {
        since_ = clock_();
        asks_locked(agent_locked(kMain));
    }
}

void RunBoard::seed_todo(const std::vector<tools::TodoItem>& items) {
    const std::scoped_lock lock(mutex_);
    run_.todo = items;
    run_.todo_at = clock_();
}

bool RunBoard::todo_is_old_locked() const {
    constexpr int kCalls = 30;
    constexpr std::chrono::minutes kAge{10};
    return !run_.todo.empty() && run_.calls_since >= kCalls && clock_() - run_.todo_at >= kAge;
}

std::vector<ui::CheckGroup> RunBoard::checklist() const {
    const std::scoped_lock lock(mutex_);
    std::vector<ui::CheckGroup> out;
    for (const auto& g : tools::by_pr(run_.todo)) {
        ui::CheckGroup group{.title = g.pr,
                             .waits = g.pr.empty() ? std::vector<std::string>{}
                                                   : tools::waits_for_pr(run_.todo, g.pr)};
        for (const auto& i : g.items) {
            group.items.push_back(
                {.text = i.text,
                 .state = i.status == tools::TodoStatus::done          ? ui::CheckState::done
                          : i.status == tools::TodoStatus::in_progress ? ui::CheckState::active
                          : i.status == tools::TodoStatus::dropped     ? ui::CheckState::dropped
                                                                       : ui::CheckState::open,
                 .why = i.why,
                 .waits = tools::waits_on_item(run_.todo, i)});
        }
        out.push_back(std::move(group));
    }
    return out;
}

bool RunBoard::take_checklist_news() {
    const std::scoped_lock lock(mutex_);
    return std::exchange(run_.todo_news, false);
}

void RunBoard::decide(std::vector<std::string> lines) {
    const std::scoped_lock lock(mutex_);
    // Each round of picks adds to the run's (decision 017); begin() starts a run with none.
    run_.decided.insert(run_.decided.end(),
                        std::make_move_iterator(lines.begin()),
                        std::make_move_iterator(lines.end()));
}

void RunBoard::stop() {
    const std::scoped_lock lock(mutex_);
    before_pause_ = elapsed_locked();
    since_.reset();
    forget_calls_locked(kMain);
}

std::chrono::seconds RunBoard::elapsed_locked() const {
    return before_pause_ +
           (since_ ? std::chrono::duration_cast<std::chrono::seconds>(clock_() - *since_)
                   : std::chrono::seconds{0});
}

std::chrono::seconds RunBoard::elapsed() const {
    const std::scoped_lock lock(mutex_);
    return elapsed_locked();
}

std::chrono::seconds RunBoard::worked_locked() const {
    return elapsed_locked() + std::chrono::duration_cast<std::chrono::seconds>(run_.earlier.worked);
}

Ledger::Totals RunBoard::used_locked(const Ledger::Totals& spent) const {
    const auto& earlier = run_.earlier;
    auto here = spent;
    here.tokens -= run_.before.tokens;
    here.cost_usd = here.cost_usd.transform(
        [this](double usd) { return usd - run_.before.cost_usd.value_or(0); });
    return here + Ledger::Totals{.tokens = earlier.tokens,
                                 .cost_usd = earlier.cost_usd,
                                 .estimated = earlier.estimated};
}

RunBoard::Agent* RunBoard::find_locked(std::string_view name) {
    const auto it = std::ranges::find(
        run_.agents, name, [](const Agent& a) { return std::string_view{a.row.name}; });
    return it == run_.agents.end() ? nullptr : &*it;
}

RunBoard::Agent& RunBoard::agent_locked(std::string_view name) {
    if (auto* const known = find_locked(name)) {
        return *known;
    }
    const auto now = clock_();
    return run_.agents.emplace_back(Agent{.row = {.name = std::string{name}, .action = "starting"},
                                          .started = now,
                                          .asked = now,
                                          .streaming = std::nullopt,
                                          .replied = std::nullopt,
                                          .asks = {}});
}

void RunBoard::asks_locked(Agent& agent) const {
    agent.asked = clock_();
    agent.streaming.reset();
    agent.replied.reset();
    agent.judged = false;
}

RunBoard::Doing RunBoard::doing_locked(const Agent& agent) const {
    const Call* longest = nullptr;
    for (const auto& [key, call] : calls_) {
        if (key.first == agent.row.name && (longest == nullptr || call.since < longest->since)) {
            longest = &call;
        }
    }
    if (longest != nullptr) {
        return {.what = text_of(longest->call), .since = longest->since, .calls = true};
    }
    if (!agent.replied) {
        return {.what = agent.streaming ? "writing" : "thinking",
                .since = agent.streaming.value_or(agent.asked)};
    }
    // Its turn is over. An agent's then ends, unless something it started still runs.
    const auto since = *agent.replied;
    auto left_or_finishing =
        agent.left.empty()
            ? Doing{.what = "finishing", .since = since}
            : Doing{.what = "waiting for " + agent.left, .since = since, .waits = true};
    if (agent.row.name != kMain) {
        return left_or_finishing;
    }
    if (run_.met) {
        return {.what = "finishing", .since = since};
    }
    if (agent.judged) {
        return {.what = "judge", .since = since};
    }
    // Main's never ends while an agent works for it.
    const auto at_work = [](const Agent& a) {
        return a.row.name != kMain && a.row.state == ui::AgentState::working;
    };
    if (const auto n = std::ranges::count_if(run_.agents, at_work); n > 0) {
        return {.what =
                    "waiting for " + (n == 1 ? std::ranges::find_if(run_.agents, at_work)->row.name
                                             : std::format("{} agents", n)),
                .since = since,
                .waits = true};
    }
    return left_or_finishing;
}

std::pair<int, int> RunBoard::progress_locked() const {
    if (todo_is_old_locked()) {
        return {0, 0};
    }
    return counted_locked();
}

std::pair<int, int> RunBoard::counted_locked() const {
    const auto done =
        std::ranges::count(run_.todo, tools::TodoStatus::done, &tools::TodoItem::status);
    // What was dropped is no part of the work.
    const auto counted = std::ranges::count_if(
        run_.todo, [](const tools::TodoItem& t) { return t.status != tools::TodoStatus::dropped; });
    return {static_cast<int>(done), static_cast<int>(counted)};
}

std::uint64_t RunBoard::subs_tokens_locked() const {
    return std::accumulate(
        run_.agents.begin(), run_.agents.end(), std::uint64_t{0}, [](auto sum, const Agent& a) {
            return a.row.name == kMain ? sum : sum + a.row.tokens;
        });
}

// Every stage follows from something that happened: a file written, a PR opened or merged. A run
// that changed nothing (a question) has no map, nor has a plain line: nobody said that it ships.
std::vector<ui::Stage> RunBoard::stages_locked() const {
    using S = ui::StageState;
    if (run_.plain) {
        return {};
    }
    const bool planx = run_.command == "planx";
    const auto plan = facts_->plan();
    // /feature is given its plan: what it writes there is not planning.
    const bool planned = !plan.dir.empty() && run_.command != "feature";
    const auto known = prs();
    if (!planx && run_.command != "feature" && !run_.spec && !planned && !plan.built &&
        known.empty()) {
        return {};
    }
    std::vector<ui::Stage> out;
    if (run_.spec) {
        out.push_back({.name = "spec", .state = planned || plan.built ? S::done : S::active});
    }
    std::vector<ui::PrState> plan_prs;
    std::vector<ui::PrState> build_prs;
    for (const auto& pr : known) {
        const bool of_plan = planned && (std::ranges::contains(plan.open_prs, pr.number) ||
                                         std::ranges::contains(plan.merged_prs, pr.number));
        (of_plan ? plan_prs : build_prs).push_back(pr);
    }
    const auto is_merged = [](const ui::PrState& pr) { return pr.state == "merged"; };
    if (planx || planned) {
        out.push_back(
            {.name = "plan", .state = plan.built || !plan_prs.empty() ? S::done : S::active});
        if (!plan_prs.empty()) {
            out.push_back(
                {.name = "merged",
                 .state = std::ranges::all_of(plan_prs, is_merged) ? S::done : S::active});
        }
    }
    if (planx) {
        return out;
    }
    const bool shipped = !build_prs.empty() && std::ranges::all_of(build_prs, is_merged);
    const auto [done, total] = progress_locked();
    const bool building = plan.built || !build_prs.empty() || out.empty();
    out.push_back({.name = "build",
                   .state = shipped || run_.met ? S::done
                            : building          ? S::active
                                                : S::ahead,
                   .done = done,
                   .total = total});
    out.push_back({.name = "ship",
                   .state = shipped             ? S::done
                            : build_prs.empty() ? S::ahead
                                                : S::active});
    return out;
}

ui::RunView RunBoard::whole_view(const Ledger& ledger, std::optional<std::int64_t> compact_at) {
    const std::scoped_lock lock(mutex_);
    auto v = view_locked(ledger.totals(), ledger.session(), compact_at);
    v.elapsed = worked_locked();
    v.tokens_subs += unsigned_of(run_.earlier.tokens_subs);
    return v;
}

ui::RunView RunBoard::view(const Ledger::Totals& spent, std::optional<std::int64_t> compact_at) {
    const std::scoped_lock lock(mutex_);
    return view_locked(spent, spent, compact_at);
}

ui::RunView RunBoard::view_locked(const Ledger::Totals& spent,
                                  const Ledger::Totals& shown,
                                  std::optional<std::int64_t> compact_at) {
    ui::RunView v;
    v.goal = run_.goal;
    for (const auto& a : run_.agents) {
        if (!a.row.model.empty()) {
            v.models.emplace_back(ui::show::model(a.row.model)); // the row is for a glance
        }
    }
    v.elapsed = elapsed_locked();
    const auto [done, total] = progress_locked();
    v.done = done;
    v.total = total;
    // A frame drawn before begin() promises nothing either: what starts may be a plain line.
    v.plain = run_.plain || !since_;
    if (const auto eta = run_.eta.left(total - done, v.elapsed); eta && !run_.plain) {
        v.eta = eta->left;
        v.eta_range = eta->range;
    }
    const auto known = prs();
    v.prs_merged = merged_of(known);
    v.prs_opened = static_cast<int>(known.size());
    v.tokens = unsigned_of(shown.tokens);
    v.tokens_subs = subs_tokens_locked();
    v.cost.usd = shown.cost_usd;
    v.cost.estimated = shown.estimated;
    // This run's own money, all of it: what the session spent on others is not part of its pace.
    const auto used = used_locked(spent).cost_usd;
    if (used && shown.cost_usd && total > 0 && !run_.plain) {
        run_.projection.update(*used, static_cast<double>(done) / total);
        if (const auto p = run_.projection.projected(); p && done < total) {
            v.cost.projected_usd = *shown.cost_usd + std::max(*p - *used, 0.0);
        }
    }
    v.stages = stages_locked();
    v.compacting = compact_at && run_.main_context * 10 >= *compact_at * 9;
    if (const auto until = resumes_locked()) {
        v.resumes_at = until_text(*until, std::chrono::system_clock::now());
    }
    for (const auto& [provider, since] : down_) {
        v.waits_for += (v.waits_for.empty() ? "" : ", ") + since;
    }
    // One that asks another provider, or a command, goes on meanwhile.
    v.stalled = std::ranges::none_of(run_.agents, [this](const Agent& a) {
        return a.row.state == ui::AgentState::working && held_up_locked(a, doing_locked(a)).empty();
    });
    return v;
}

std::string RunBoard::held_up_locked(const Agent& agent, const Doing& now) const {
    if (now.calls || now.waits || agent.streaming) {
        return {}; // none of that needs a provider, or one answers it
    }
    const std::string_view asks = agent.asks.empty() ? agent.row.model : agent.asks;
    if (const auto until = parked_locked(asks)) {
        return "waiting: out of fuel until " + until_text(*until, std::chrono::system_clock::now());
    }
    const auto down = down_.find(asks.substr(0, asks.find('/')));
    return down == down_.end() ? std::string{} : "waiting for " + down->second;
}

std::vector<ui::AgentRow> RunBoard::rows(bool main) const {
    const std::scoped_lock lock(mutex_);
    std::vector<ui::AgentRow> out;
    for (const auto& a : run_.agents) {
        if (a.row.name == kMain && !main) {
            continue;
        }
        auto row = a.row;
        row.elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            row.finished_at.value_or(clock_()) - a.started);
        if (a.row.name == kMain) {
            row.elapsed = worked_locked();
        }
        if (row.state == ui::AgentState::working) {
            auto now = doing_locked(a);
            if (auto held_up = held_up_locked(a, now); !held_up.empty()) {
                row.action = std::move(held_up); // since or until when is in it
                row.state = ui::AgentState::waiting;
            } else {
                row.action = std::move(now.what);
                row.step = std::chrono::duration_cast<std::chrono::seconds>(clock_() - now.since);
                row.state = now.waits ? ui::AgentState::waiting : ui::AgentState::working;
            }
        }
        out.push_back(std::move(row));
    }
    return out;
}

std::optional<std::chrono::system_clock::time_point>
RunBoard::parked_locked(std::string_view model) const {
    const auto it = parked_.find(model);
    return it != parked_.end() && it->second > std::chrono::system_clock::now()
               ? std::optional{it->second}
               : std::nullopt;
}

std::optional<std::chrono::system_clock::time_point> RunBoard::resumes_locked() const {
    const auto asked = [this](std::string_view model) {
        return std::ranges::any_of(run_.agents, [model](const Agent& a) {
            return a.judged ? a.judge == model
                            : a.row.state == ui::AgentState::working &&
                                  (a.asks.empty() ? a.row.model : a.asks) == model;
        });
    };
    std::optional<std::chrono::system_clock::time_point> first;
    for (const auto& [model, _] : parked_) {
        const auto until = parked_locked(model);
        if (until && (!first || *until < *first) && asked(model)) {
            first = until;
        }
    }
    return first;
}

int RunBoard::prs_open() const {
    return open_prs(prs());
}

ui::PulseSnapshot RunBoard::pulse_state() const {
    const std::scoped_lock lock(mutex_);
    ui::PulseSnapshot s;
    s.goal = run_.goal;
    for (const auto& item : run_.done_when) {
        s.done_when.emplace_back(item, run_.met);
    }
    for (const auto& gap : run_.gaps) {
        s.done_when.emplace_back("judge's gap: " + gap, false);
    }
    if (!todo_is_old_locked()) { // else the calls below tell more than the list does
        for (const auto& t : run_.todo) {
            s.todo.emplace_back(t.text, std::string{tools::name_of(t.status)});
        }
    }
    s.prs = prs();
    for (const auto& a : run_.agents) {
        if (a.row.state == ui::AgentState::working) {
            s.agents.emplace_back(a.row.name, a.row.action);
        }
    }
    for (const auto& t : recent_) {
        s.recent.push_back(std::format("{} {} {} {}", t.ok ? "✓" : "✗", t.name, t.summary, t.note));
    }
    s.elapsed = worked_locked();
    s.finished = run_.finished;
    return s;
}

std::optional<std::chrono::seconds> RunBoard::pace() const {
    const std::scoped_lock lock(mutex_);
    const auto [done, total] = progress_locked();
    const auto pace = run_.eta.pace(total - done, elapsed_locked());
    return pace ? std::optional{pace->left} : std::nullopt;
}

void RunBoard::set_eta(std::chrono::seconds eta, std::optional<std::chrono::seconds> range) {
    const std::scoped_lock lock(mutex_);
    run_.eta.said({.left = eta, .range = range.value_or(eta / 4)}, elapsed_locked());
}

ui::Report RunBoard::report(std::string outcome, const Ledger::Totals& spent) const {
    const std::scoped_lock lock(mutex_);
    ui::Report r;
    r.outcome = std::move(outcome);
    r.plain = run_.plain;
    r.elapsed = worked_locked();
    const auto used = used_locked(spent);
    r.tokens = unsigned_of(used.tokens);
    r.tokens_subs = subs_tokens_locked() + unsigned_of(run_.earlier.tokens_subs);
    r.cost.usd = used.cost_usd;
    r.cost.estimated = used.cost_usd && used.estimated;
    r.unknown = run_.earlier.unknown;
    if (const auto files = facts_->files(); !files.empty()) {
        std::string changed;
        int added = 0;
        int removed = 0;
        for (std::size_t i = 0; i < files.size(); ++i) {
            const auto& file = files[i];
            added += file.added;
            removed += file.removed;
            if (i < kFilesNamed) {
                changed += (changed.empty() ? "" : ", ") + file.path;
            }
        }
        r.changed.push_back(std::format("{} (+{} −{}, {} file{})",
                                        changed,
                                        added,
                                        removed,
                                        files.size(),
                                        files.size() == 1 ? "" : "s"));
    }
    r.decided = run_.decided;
    auto checks = facts_->check_rows();
    r.failed = std::move(checks.failed);
    r.verified = std::move(checks.verified);
    r.timings = facts_->timings();
    std::ranges::move(checks.unknown, std::back_inserter(r.unknown));
    std::ranges::move(facts_->unknown_prs(), std::back_inserter(r.unknown));
    r.prs = pull_requests_locked();
    if (!run_.met) {
        r.deferred = run_.gaps;
    }
    if (!run_.todo.empty()) {
        const auto [done, of] = counted_locked();
        const auto age = std::chrono::duration_cast<std::chrono::seconds>(clock_() - run_.todo_at);
        const auto open = [](const tools::TodoItem& t) {
            return t.status == tools::TodoStatus::pending ||
                   t.status == tools::TodoStatus::in_progress;
        };
        // The judge saw the goal met: an item nobody ticked off is no work that is left.
        const bool all_met = run_.met && std::ranges::any_of(run_.todo, open);
        if (!all_met) {
            const auto counted = static_cast<std::size_t>(of);
            r.plan.push_back(
                ui::done_of(static_cast<std::size_t>(done), counted, run_.todo.size() - counted) +
                (todo_is_old_locked()
                     ? std::format(" {} ago, not updated since", ui::show::duration(age))
                     : ""));
        }
        // Cut nothing: every item that was dropped, then every one still open.
        for (const auto& t : run_.todo) {
            if (t.status == tools::TodoStatus::dropped) {
                r.plan.push_back(
                    std::format("✗ {}: {}", t.text, t.why.empty() ? "no reason given" : t.why));
            }
        }
        for (const auto& t : run_.todo) {
            if (!all_met && open(t)) {
                r.plan.push_back("○ " + t.text);
            }
        }
        if (done == of && r.plan.size() == 1) {
            r.plan.clear(); // all of it, and nothing dropped: `done` says that
        }
    }
    return r;
}

std::vector<ui::PrOutcome> RunBoard::pull_requests_locked() const {
    std::vector<ui::PrOutcome> out;
    for (const auto& pr : facts_->ledger().entries()) {
        if (!pr.state.empty()) { // one that was only reviewed is not the run's
            const auto title = run_.pr_titles.find(pr.number);
            out.push_back({.number = pr.number,
                           .state = std::string(agent::state_shown(pr)),
                           .repo = {},
                           .url = pr.url,
                           .title = title == run_.pr_titles.end() ? std::string{} : title->second});
        }
    }
    for (const auto& pr : facts_->other_prs()) {
        out.push_back({.number = pr.number, .state = pr.state, .repo = pr.repo, .url = pr.url});
    }
    return out;
}

std::vector<ui::PrOutcome> RunBoard::pull_requests() const {
    const std::scoped_lock lock(mutex_);
    return pull_requests_locked();
}

std::vector<tools::TodoItem> RunBoard::todo() const {
    const std::scoped_lock lock(mutex_);
    return run_.todo;
}

std::vector<ui::ToolLine> RunBoard::recent() const {
    const std::scoped_lock lock(mutex_);
    return {recent_.begin(), recent_.end()};
}

void RunBoard::set_todo_locked(const provider::ToolCall& call) {
    const auto* items = call.args.if_contains("items");
    if (items == nullptr || !items->is_array()) {
        return;
    }
    std::vector<tools::TodoItem> next;
    for (const auto& item : items->get_array()) {
        if (const auto* o = item.if_object()) {
            next.push_back(tools::todo_item_of(*o));
        }
    }
    // The tool's own rule: what the model left out is kept, as the model is shown.
    auto updated = tools::update_todo(run_.todo, std::move(next)).items;
    const auto finished = [](const std::vector<tools::TodoItem>& list) {
        std::vector<std::string> out;
        for (const auto& g : tools::by_pr(list)) {
            if (!g.pr.empty() && g.finished()) {
                out.push_back(g.pr);
            }
        }
        return out;
    };
    const auto was_finished = finished(run_.todo);
    run_.todo_news = run_.todo_news || (run_.todo.empty() && !updated.empty()) ||
                     std::ranges::any_of(finished(updated), [&](const std::string& pr) {
                         return !std::ranges::contains(was_finished, pr);
                     });
    std::vector<std::string> newly_done;
    for (const auto& t : updated) {
        const bool was_done = std::ranges::any_of(run_.todo, [&](const tools::TodoItem& o) {
            return o.text == t.text && o.status == tools::TodoStatus::done;
        });
        if (t.status == tools::TodoStatus::done && !was_done) {
            newly_done.push_back(t.text);
        }
    }
    run_.todo = std::move(updated);
    run_.todo_at = clock_();
    run_.calls_since = 0;
    if (newly_done.empty()) {
        return;
    }
    // Items finished together share the time since the last one did.
    const auto before = std::accumulate(run_.finished.begin(),
                                        run_.finished.end(),
                                        std::chrono::seconds{0},
                                        [](auto sum, auto& f) { return sum + f.second; });
    const auto each = std::max(elapsed_locked() - before, std::chrono::seconds{0}) /
                      static_cast<std::int64_t>(newly_done.size());
    run_.eta.finished(newly_done.size(), elapsed_locked());
    for (auto& text : newly_done) {
        run_.finished.emplace_back(std::move(text), each);
    }
}

// The run's PRs are the ledger's, which hears of a result before the board does: opened or merged
// by one of its agents, with the state last seen. One that was only reviewed is not the run's.
std::vector<ui::PrState> RunBoard::prs() const {
    std::vector<ui::PrState> out;
    for (const auto& pr : facts_->ledger().entries()) {
        if (!pr.state.empty()) {
            out.push_back({.number = pr.number, .state = std::string(agent::state_shown(pr))});
        }
    }
    return out;
}

// An Esc cuts calls off: their results never come.
void RunBoard::forget_calls_locked(std::string_view agent) {
    std::erase_if(calls_, [&](const auto& entry) { return entry.first.first == agent; });
}

void RunBoard::on_tool(std::string_view agent, const provider::ToolCall& call) {
    const std::scoped_lock lock(mutex_);
    agent_locked(agent).row.action = text_of(call);
    calls_.insert_or_assign({std::string{agent}, call.id}, Call{.call = call, .since = clock_()});
}

void RunBoard::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    const std::scoped_lock lock(mutex_);
    auto& who = agent_locked(agent);
    asks_locked(who); // the next reply is asked for once its calls have their results
    const auto it = calls_.find({std::string{agent}, result.call_id});
    if (it == calls_.end()) {
        return;
    }
    const auto call = std::move(it->second.call);
    calls_.erase(it);
    if (left_running(call, result)) {
        who.left = "a command";
    } else if (const auto branch = watched_branch(call, result); !branch.empty()) {
        // Red there wakes main, whoever merged.
        agent_locked(kMain).left = std::format("{}'s checks", branch);
    }
    run_.calls_since += agent == kMain && call.name != "todo" ? 1 : 0;
    auto line = tool_line_of(call, result);
    line.diff = diff_of(call, result);
    for (auto* const text : {&line.output, &line.diff}) {
        text->resize(std::min(text->size(), kOutputKept));
    }
    recent_.push_back(std::move(line));
    if (recent_.size() > kRecentMax) {
        recent_.pop_front();
    }
    // A script the agent writes for itself is no change of the user's files.
    if (auto edit = edit_fact(call, result); edit && !facts_->is_scratch(edit->path)) {
        run_.spec = run_.spec || (edit->path.contains("docs/idea/") && !facts_->plan().built &&
                                  run_.command != "feature");
    }
    if (call.name == "pr_write") {
        for (const auto& act : pr_acts(call, result)) {
            if (const auto* title = call.args.if_contains("title");
                act.did == PrAct::Did::opened && act.dir.empty() && title != nullptr &&
                title->is_string()) { // of another repo's its number says nothing here
                run_.pr_titles[act.number] = title->get_string();
            }
        }
    }
    if (agent != kMain || result.is_error) {
        return;
    }
    if (call.name == "todo") {
        set_todo_locked(call);
    } else if (call.name == "done_when") {
        run_.done_when.clear();
        if (const auto* items = call.args.if_contains("items");
            items != nullptr && items->is_array()) {
            for (const auto& item : items->get_array()) {
                if (item.is_string()) {
                    run_.done_when.emplace_back(item.get_string());
                }
            }
        }
    }
}

void RunBoard::on_agent(std::string_view name,
                        std::string_view /*role*/,
                        agent::AgentPhase state,
                        std::string_view model,
                        const std::vector<std::string>& /*files*/) {
    auto served = about_ ? about_(model) : Served{};
    const std::scoped_lock lock(mutex_);
    auto& a = agent_locked(name);
    a.row.model = model;
    a.row.context_window = unsigned_of(served.window);
    a.row.served_by = std::move(served.by);
    if (state == agent::AgentPhase::start) {
        asks_locked(a);
        a.left.clear(); // it waits for no command of an earlier brief
        a.row.state = ui::AgentState::working;
        a.row.action = "starting";
        a.row.finished_at.reset(); // back for a follow-up
        return;
    }
    forget_calls_locked(name);
    a.row.state =
        state == agent::AgentPhase::failed ? ui::AgentState::failed : ui::AgentState::done;
    a.row.action = state == agent::AgentPhase::failed ? "stopped before it finished" : "done";
    a.row.finished_at = clock_();
}

void RunBoard::on_usage(std::string_view agent,
                        std::string_view model,
                        const provider::Usage& usage) {
    const auto cost = price_ ? price_(model, usage) : std::nullopt;
    auto served = about_ ? about_(model) : Served{};
    const std::scoped_lock lock(mutex_);
    auto& a = agent_locked(agent);
    auto& row = a.row;
    row.model = model;
    row.context_window = unsigned_of(served.window);
    row.served_by = std::move(served.by);
    const auto now = clock_();
    const std::chrono::duration<double> streamed = now - a.streaming.value_or(a.asked);
    if (usage.out > 0 && streamed.count() > 0) {
        row.out_tps = static_cast<double>(usage.out) / streamed.count();
    }
    asks_locked(a);  // a reply that was cut is followed by the next one at once
    a.replied = now; // any other by its calls, or by none
    row.tokens_in += unsigned_of(usage.in + usage.cache_write);
    row.tokens_out += unsigned_of(usage.out);
    row.tokens_cached += unsigned_of(usage.cache_read);
    row.tokens = row.tokens_in + row.tokens_out + row.tokens_cached;
    a.unpriced = a.unpriced || !cost;
    row.cost_usd = a.unpriced ? std::nullopt : std::optional{row.cost_usd.value_or(0.0) + *cost};
    if (agent == kMain) {
        run_.main_context = usage.in + usage.cache_read + usage.cache_write + usage.out;
    }
}

void RunBoard::on_text(std::string_view agent, std::string_view /*delta*/) {
    const std::scoped_lock lock(mutex_);
    auto& a = agent_locked(agent);
    if (!a.streaming) {
        a.streaming = clock_();
        a.replied.reset();
    }
}

void RunBoard::on_ask(std::string_view agent, std::string_view model) {
    const std::scoped_lock lock(mutex_);
    if (auto* const who = find_locked(agent)) { // the judge has no row
        asks_locked(*who);
        who->asks = model;
        if (who->row.model.empty()) {
            who->row.model = model;
        }
    }
}

void RunBoard::on_restart(std::string_view agent) {
    const std::scoped_lock lock(mutex_);
    asks_locked(agent_locked(agent)); // the cut reply's time is no part of the next one
}

void RunBoard::on_judging(std::string_view model) {
    const std::scoped_lock lock(mutex_);
    auto& main = agent_locked(kMain);
    main.replied = clock_();
    main.judged = true;
    main.judge = model;
}

void RunBoard::on_judge(const agent::Verdict& verdict) {
    const std::scoped_lock lock(mutex_);
    run_.met = verdict.met;
    run_.gaps = verdict.gaps;
    auto& main = agent_locked(kMain);
    main.judged = false;
    if (verdict.met || verdict.wait.value_or(false)) {
        main.replied = clock_();
        if (verdict.met) {
            main.left.clear();
        } else if (main.left.empty()) { // the judge saw that something still runs
            main.left = "a command";
        }
    } else {
        asks_locked(main); // about the gaps
    }
}

void RunBoard::on_mail(std::string_view from, std::string_view to, std::string_view /*text*/) {
    const std::scoped_lock lock(mutex_);
    for (auto& a : run_.agents) {
        // It wakes who waits; anybody else reads it with the next request.
        if (a.replied && a.row.name != from && (to == "all" || a.row.name == to) &&
            !(a.row.name == kMain && run_.met)) {
            asks_locked(a);
        }
    }
}

void RunBoard::on_compact(std::string_view agent, std::int64_t /*before*/, std::int64_t after) {
    const std::scoped_lock lock(mutex_);
    if (auto* const who = find_locked(agent)) {
        asks_locked(*who); // a request waited for it
    }
    if (agent == kMain) {
        run_.main_context = after;
    }
}

void RunBoard::on_park(const provider::Park& park) {
    const std::scoped_lock lock(mutex_);
    parked_.insert_or_assign(park.model, park.until);
}

void RunBoard::on_unpark() {
    const std::scoped_lock lock(mutex_);
    parked_.clear();
}

void RunBoard::on_wait(std::string_view provider,
                       std::chrono::system_clock::time_point since,
                       std::string_view /*why*/) {
    const std::scoped_lock lock(mutex_);
    down_.insert_or_assign(std::string{provider},
                           std::format("{} since {}", provider, ui::show::clock_hm(since)));
}

void RunBoard::on_wait_over(std::string_view provider, bool /*answered*/) {
    const std::scoped_lock lock(mutex_);
    if (const auto it = down_.find(provider); it != down_.end()) {
        down_.erase(it);
    }
}

ui::Report scrubbed(ui::Report report, const std::function<std::string(std::string_view)>& scrub) {
    report.outcome = scrub(report.outcome);
    for (auto* const items : {&report.decided,
                              &report.changed,
                              &report.verified,
                              &report.timings,
                              &report.failed,
                              &report.deferred,
                              &report.plan,
                              &report.unknown}) {
        for (auto& item : *items) {
            item = scrub(item);
        }
    }
    if (report.running) {
        std::ranges::transform(*report.running, report.running->begin(), scrub);
    }
    return report;
}

} // namespace lol::app
