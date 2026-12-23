#include "lol/app/run_board.hpp"

#include "lol/agent/judge.hpp"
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

int merged_of(const std::vector<ui::PrState>& prs) {
    return static_cast<int>(
        std::ranges::count_if(prs, [](const auto& pr) { return pr.state == "merged"; }));
}

} // namespace

RunBoard::RunBoard(std::shared_ptr<const RunFacts> facts, Price price, Window window, Clock clock)
    : facts_(std::move(facts))
    , price_(std::move(price))
    , window_(std::move(window))
    , clock_(std::move(clock)) {
}

void RunBoard::begin(std::string goal,
                     std::string_view command,
                     const Ledger::Totals& spent,
                     Earlier earlier) {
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

RunBoard::Agent& RunBoard::agent_locked(std::string_view name) {
    const auto it = std::ranges::find(
        run_.agents, name, [](const Agent& a) { return std::string_view{a.row.name}; });
    if (it != run_.agents.end()) {
        return *it;
    }
    const auto now = clock_();
    return run_.agents.emplace_back(Agent{.row = {.name = std::string{name}, .action = "starting"},
                                          .started = now,
                                          .asked = now,
                                          .streaming = std::nullopt});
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
// that changed nothing (a question) has no map.
std::vector<ui::Stage> RunBoard::stages_locked() const {
    using S = ui::StageState;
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

ui::RunView RunBoard::view(const Ledger::Totals& spent, std::optional<std::int64_t> compact_at) {
    const std::scoped_lock lock(mutex_);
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
    if (const auto eta = run_.eta.left(total - done, v.elapsed)) {
        v.eta = eta->left;
        v.eta_range = eta->range;
    }
    const auto known = prs();
    v.prs_merged = merged_of(known);
    v.prs_opened = static_cast<int>(known.size());
    v.tokens = unsigned_of(spent.tokens);
    v.tokens_subs = subs_tokens_locked();
    v.cost.usd = spent.cost_usd;
    v.cost.estimated = spent.estimated;
    if (spent.cost_usd && total > 0) {
        // This run's own money: what the session spent before it is not part of its pace.
        const auto before = run_.before.cost_usd.value_or(0.0);
        run_.projection.update(*spent.cost_usd - before, static_cast<double>(done) / total);
        if (const auto p = run_.projection.projected(); p && done < total) {
            v.cost.projected_usd = std::max(before + *p, *spent.cost_usd);
        }
    }
    v.stages = stages_locked();
    v.compacting = compact_at && run_.main_context * 10 >= *compact_at * 9;
    if (const auto until = parked_locked()) {
        v.resumes_at = until_text(*until, std::chrono::system_clock::now());
    }
    for (const auto& [provider, since] : down_) {
        v.waits_for += (v.waits_for.empty() ? "" : ", ") + since;
    }
    return v;
}

std::vector<ui::AgentRow> RunBoard::rows(bool main) const {
    const std::scoped_lock lock(mutex_);
    const auto until = parked_locked();
    std::vector<ui::AgentRow> out;
    for (const auto& a : run_.agents) {
        if (a.row.name == kMain && !main) {
            continue;
        }
        auto row = a.row;
        row.elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            row.finished_at.value_or(clock_()) - a.started);
        if (a.row.name == kMain) {
            row.elapsed = elapsed_locked();
        }
        if (until && row.state == ui::AgentState::working) {
            row.state = ui::AgentState::waiting;
            row.action = "waiting: out of fuel until " +
                         until_text(*until, std::chrono::system_clock::now());
        }
        if (const auto down = down_.find(row.model.substr(0, row.model.find('/')));
            down != down_.end() && row.state == ui::AgentState::working) {
            row.state = ui::AgentState::waiting;
            row.action = "waiting for " + down->second;
        }
        out.push_back(std::move(row));
    }
    return out;
}

std::optional<std::chrono::system_clock::time_point> RunBoard::parked_locked() const {
    return parked_ && *parked_ > std::chrono::system_clock::now() ? parked_ : std::nullopt;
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
    s.elapsed = elapsed_locked();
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
    const auto& earlier = run_.earlier;
    r.elapsed = elapsed_locked() + std::chrono::duration_cast<std::chrono::seconds>(earlier.worked);
    r.tokens = unsigned_of(spent.tokens - run_.before.tokens) + unsigned_of(earlier.tokens);
    r.tokens_subs = subs_tokens_locked() + unsigned_of(earlier.tokens_subs);
    // Both or none: the one without the other would pass for the whole.
    const bool priced =
        (spent.tokens == 0 || spent.cost_usd) && (earlier.tokens == 0 || earlier.cost_usd);
    if (priced && (spent.cost_usd || earlier.cost_usd)) {
        r.cost.usd = spent.cost_usd.value_or(0.0) - run_.before.cost_usd.value_or(0.0) +
                     earlier.cost_usd.value_or(0.0);
        r.cost.estimated = spent.estimated || earlier.estimated;
    }
    r.unknown = earlier.unknown;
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
    for (const auto& pr : facts_->ledger().entries()) {
        if (!pr.state.empty()) { // one that was only reviewed is not the run's
            r.prs.push_back({.number = pr.number, .state = pr.state, .repo = {}, .url = pr.url});
        }
    }
    for (const auto& pr : facts_->other_prs()) {
        r.prs.push_back({.number = pr.number, .state = pr.state, .repo = pr.repo, .url = pr.url});
    }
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

std::vector<ui::ToolLine> RunBoard::recent() const {
    const std::scoped_lock lock(mutex_);
    return {recent_.begin(), recent_.end()};
}

std::optional<std::chrono::system_clock::time_point> RunBoard::parked_until() const {
    const std::scoped_lock lock(mutex_);
    return parked_locked();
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
            out.push_back({.number = pr.number, .state = pr.state});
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
    const auto what = call_summary(call);
    agent_locked(agent).row.action = call.name + (what.empty() ? "" : " " + what);
    calls_.insert_or_assign({std::string{agent}, call.id}, call);
}

void RunBoard::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    const std::scoped_lock lock(mutex_);
    auto& who = agent_locked(agent);
    who.asked = clock_(); // the next reply is asked for once its calls have their results
    who.streaming.reset();
    const auto it = calls_.find({std::string{agent}, result.call_id});
    if (it == calls_.end()) {
        return;
    }
    const auto call = std::move(it->second);
    calls_.erase(it);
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
    const auto window = window_ ? window_(model) : 0;
    const std::scoped_lock lock(mutex_);
    auto& a = agent_locked(name);
    a.row.model = model;
    a.row.context_window = unsigned_of(window);
    if (state == agent::AgentPhase::start) {
        a.asked = clock_();
        a.streaming.reset();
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
    const auto window = window_ ? window_(model) : 0;
    const std::scoped_lock lock(mutex_);
    auto& a = agent_locked(agent);
    auto& row = a.row;
    row.model = model;
    row.context_window = unsigned_of(window);
    const auto now = clock_();
    const std::chrono::duration<double> streamed = now - a.streaming.value_or(a.asked);
    if (usage.out > 0 && streamed.count() > 0) {
        row.out_tps = static_cast<double>(usage.out) / streamed.count();
    }
    a.asked = now; // a reply with no calls is followed by the next one at once
    a.streaming.reset();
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
    }
}

void RunBoard::on_restart(std::string_view agent) {
    const std::scoped_lock lock(mutex_);
    auto& a = agent_locked(agent);
    a.asked = clock_(); // asked again: the cut reply's time is no part of the next one
    a.streaming.reset();
}

void RunBoard::on_judge(const agent::Verdict& verdict) {
    const std::scoped_lock lock(mutex_);
    run_.met = verdict.met;
    run_.gaps = verdict.gaps;
}

void RunBoard::on_compact(std::string_view agent, std::int64_t /*before*/, std::int64_t after) {
    const std::scoped_lock lock(mutex_);
    if (agent == kMain) {
        run_.main_context = after;
    }
}

void RunBoard::on_park(std::chrono::system_clock::time_point until) {
    const std::scoped_lock lock(mutex_);
    parked_ = until;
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
    return report;
}

} // namespace lol::app
