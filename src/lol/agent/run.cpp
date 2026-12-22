#include "lol/agent/run.hpp"

#include "lol/agent/bent.hpp"
#include "lol/agent/failover.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <functional>
#include <ranges>
#include <set>

namespace lol::agent {

namespace {

boost::json::object items_schema(std::string_view description) {
    return boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{
             {"items",
              boost::json::object{{"type", "array"},
                                  {"items", boost::json::object{{"type", "string"}}},
                                  {"description", description}}}}},
        {"required", boost::json::array{"items"}},
    };
}

} // namespace

void Goal::set_done_when(std::vector<std::string> items) {
    std::scoped_lock lock(mu_);
    pins_.done_when = std::move(items);
}

void Goal::set_gaps(std::vector<std::string> gaps) {
    std::scoped_lock lock(mu_);
    pins_.gaps = std::move(gaps);
}

Pins Goal::pins() const {
    std::scoped_lock lock(mu_);
    return pins_;
}

namespace {

CallOutcome record_done_when(Goal& goal, const provider::ToolCall& call) {
    const auto* items = call.args.if_contains("items");
    if (items == nullptr || !items->is_array() || items->get_array().empty()) {
        return CallOutcome{
            provider::ToolResult{call.id,
                                 "done_when needs {\"items\": [\"<checkable item>\", "
                                 "...]} with at least one item",
                                 true},
            true};
    }
    std::vector<std::string> list;
    for (const auto& item : items->get_array()) {
        if (!item.is_string()) {
            return CallOutcome{
                provider::ToolResult{call.id, "done_when items must be strings", true}, true};
        }
        list.emplace_back(item.get_string());
    }
    auto n = list.size();
    goal.set_done_when(std::move(list));
    return CallOutcome{provider::ToolResult{call.id, std::format("recorded {} items", n)}};
}

} // namespace

LocalTool done_when_tool(Goal& goal) {
    LocalTool tool;
    tool.def.name = "done_when";
    tool.def.description =
        "Record the checkable done-when list for this goal: each item provable by a command, a "
        "test, a URL or a PR state. Call it once you have looked at the repo and before the first "
        "change; call again to refine. The judge holds you to this list after every turn.";
    tool.def.schema = items_schema("one checkable item each");
    tool.run = [&goal](const provider::ToolCall& call, const CallContext& /*ctx*/) {
        return ready(record_done_when(goal, call));
    };
    return tool;
}

namespace {

// Work done on the agent's behalf (evidence, the judge), bound to its Esc. It starts on the
// agent's strand, where cancel() emits, so the check, the slot and the emit never race. An
// exception is Esc when the agent says so; otherwise a failure, returned with its message.
template <typename T>
boost::asio::awaitable<std::expected<T, std::string>>
bound_on_strand(Agent& agent, boost::asio::awaitable<T> op) {
    if (agent.cancelled()) {
        co_return std::unexpected(std::string("cancelled"));
    }
    const auto sig = agent.signal();
    try {
        co_return co_await boost::asio::co_spawn(
            agent.strand(),
            std::move(op),
            boost::asio::bind_cancellation_slot(sig->slot(), boost::asio::use_awaitable));
    } catch (const std::exception& e) {
        co_return std::unexpected(std::string(e.what()));
    }
}

template <typename T>
boost::asio::awaitable<std::expected<T, std::string>> on_behalf(Agent& agent,
                                                                boost::asio::awaitable<T> op) {
    co_return co_await boost::asio::co_spawn(
        agent.strand(), bound_on_strand(agent, std::move(op)), boost::asio::use_awaitable);
}

// Ends each gap turn. The judge does not always see what the user meant. A whole report again is
// paid for only when the work changed (Report joins anything else to the one it gave).
constexpr std::string_view kUserWins =
    "\n\nA gap that goes against the user's own words is wrong: leave it and say so. ";
// For a gap that comes back: some have no way out but the user.
constexpr std::string_view kCannotBeMet =
    "If it cannot be met at all (two things the user wants rule each other out), show that once "
    "and "
    "put the choice to them with `ask`, with every test as it was; is it refused, decide and say "
    "so. ";
// Seen: rounds for more and more access rules, until the page answered its owner with 403.
constexpr std::string_view kMainWayIn =
    "After the fix, use the main way in again as the user would: a round that breaks it is worse "
    "than the gap. ";
constexpr std::string_view kReportKept =
    "Your last report is kept: end with what is new since, in a few lines. If the work changed, "
    "lol asks for the whole report once, at the end.";
constexpr std::string_view kAnswerKept = "Your answer is kept: add only what was missing.";

constexpr std::string_view kOneReport =
    "The work is accepted. Write the final report for the whole request now, from the first change "
    "to the last, as things stand at the end: the user sees only this. No tool calls, no new work.";

// A question is sent back this often: another look rarely makes a good answer better, and the
// ladder's rungs are about work.
constexpr int kAnswerRounds = 1;

// Did this request change a file? Not its PRs: they are the session's, so a question after a run
// that opened one has some.
bool changed_something(const Evidence& evidence) {
    return !evidence.diff_stat.empty() && !evidence.diff_stat.starts_with("unavailable: ");
}

// The change and the run's PRs: what a report tells of.
std::uint64_t what_stands(const Evidence& evidence) {
    return fnv1a(std::to_string(evidence.diff_hash), fnv1a(evidence.diff_stat + evidence.ledger));
}

// Are these the gaps of the round before? A judge words one gap anew each time.
bool alike(const std::vector<std::string>& gaps, const std::vector<std::string>& before) {
    const auto words = [](const std::vector<std::string>& from) {
        std::set<std::string> out;
        for (const auto& gap : from) {
            out.merge(words_of(gap));
        }
        return out;
    };
    const auto now = words(gaps);
    const auto then = words(before);
    return gaps == before || std::min(said_in(now, then), said_in(then, now)) >= 60;
}

// "Read lines 319-513", "verify that ...": another look, not something the answer lacks.
bool asks_to_look(std::string_view gap) {
    static constexpr std::array<std::string_view, 10> kLook{"check",
                                                            "confirm",
                                                            "inspect",
                                                            "look",
                                                            "open",
                                                            "read",
                                                            "reread",
                                                            "review",
                                                            "search",
                                                            "verify"};
    if (const auto owner = gap.find("\": "); gap.starts_with('"') && owner != gap.npos) {
        gap.remove_prefix(owner + 3); // the words that owe it
    } else if (const auto item = gap.find(": "); gap.starts_with("item ") && item != gap.npos) {
        gap.remove_prefix(item + 2);
    }
    const auto text = folded(gap);
    return std::ranges::contains(kLook, std::string_view(text).substr(0, text.find(' ')));
}

// The paths and URLs in a text: `src/config.cpp`, not `2.9`; `./` before one and `:12-30` after it
// left off.
std::set<std::string_view> paths_in(std::string_view text) {
    constexpr std::string_view kBetween = " \t\r\n`'\"()[]{}<>,;|=";
    std::set<std::string_view> out;
    for (auto from = text.find_first_not_of(kBetween); from != text.npos;
         from = text.find_first_not_of(kBetween, from)) {
        auto word = text.substr(from, text.find_first_of(kBetween, from) - from);
        from += word.size();
        word = word.substr(0, word.find_last_not_of(".:!?") + 1); // npos + 1 = 0: nothing is left
        const auto name = word.find_last_not_of("0123456789-:") + 1;
        word = name < word.size() && word[name] == ':' ? word.substr(0, name) : word;
        word.remove_prefix(word.starts_with("./") ? 2 : 0);
        const auto dot = word.rfind('.');
        if (word.contains('/') || (dot != word.npos && dot + 1 < word.size() &&
                                   std::isalpha(static_cast<unsigned char>(word[dot + 1])) != 0)) {
            out.insert(word);
        }
    }
    return out;
}

// The same file, written from the root of the disk or of the repo?
bool same_path(std::string_view a, std::string_view b) {
    const auto within = [](std::string_view whole, std::string_view end) {
        return whole.starts_with('/') && whole.ends_with(end) &&
               whole.substr(0, whole.size() - end.size()).ends_with('/');
    };
    return a == b || within(a, b) || within(b, a);
}

// Was each file the gap names looked at? A read of tests/config.cpp is none of src/config.cpp.
bool looked_there(std::string_view gap, const Evidence& evidence) {
    std::set<std::string_view> seen;
    for (const auto& c : evidence.commands) {
        if (c.exit_code == 0 &&
            (c.tool == "read" || c.tool == "grep" || c.tool == "web" || c.tool == "bash")) {
            seen.merge(paths_in(c.command));
        }
    }
    return std::ranges::all_of(paths_in(gap), [&seen](std::string_view path) {
        return std::ranges::any_of(
            seen, [path](std::string_view other) { return same_path(path, other); });
    });
}

// Does the gap open with what owes it (prompts/judge.md): `item 2: …`, or words of the goal in
// quotes?
bool is_owed(std::string_view gap, std::size_t items, std::string_view goal) {
    constexpr std::string_view kItem = "item ";
    if (gap.starts_with(kItem)) {
        std::size_t n = 0;
        const auto rest = gap.substr(kItem.size());
        const auto [end, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), n);
        return ec == std::errc{} && n > 0 && n <= items &&
               rest.substr(static_cast<std::size_t>(end - rest.data())).starts_with(':');
    }
    const auto close = gap.find("\":", 1);
    return gap.starts_with('"') && close != gap.npos && close > 1 &&
           goal.contains(folded(gap.substr(1, close - 1)));
}

// A judge that finds one more thing each round buries a finished run: beside gaps that say what
// owes them, those that do not go. Alone they stay, since the judge may be right and only miss the
// form.
void keep_owed(std::vector<std::string>& gaps, const Pins& pins) {
    const auto goal = folded(pins.goal_with_user_lines());
    const auto owed = [&](const std::string& gap) {
        return is_owed(gap, pins.done_when.size(), goal);
    };
    if (std::ranges::any_of(gaps, owed)) {
        std::erase_if(gaps, std::not_fn(owed));
    }
}

// What the goal needs did not end in time, and still runs: one look, then a longer wait.
constexpr std::string_view kStillAtWork =
    "What you wait for is still at work. Look at its output once: if it hangs or goes round, stop "
    "it and fix the cause; if it gets on, end your turn again and lol waits longer.";

constexpr int kIdleWaits = 3;
// In all, whatever progress the judge sees: a server restarted again and again, each time called
// progress, is no endless run either. Progress in the evidence itself starts the count again.
constexpr int kMostWaits = 2 * kIdleWaits;
// However often the work moved between them: a run is never held by waits for ever.
constexpr int kWaitsInAll = 4 * kMostWaits;

boost::asio::awaitable<bool> sleep_for(std::chrono::milliseconds how_long) {
    boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor, how_long);
    co_await timer.async_wait(boost::asio::use_awaitable);
    co_return true;
}

double median(std::vector<double> values) {
    std::ranges::sort(values);
    const auto mid = values.size() / 2;
    return values.size() % 2 == 1 ? values[mid] : (values[mid - 1] + values[mid]) / 2;
}

// Keeps the agent's own models once the piece went to the strongest one: the next request of the
// session is the user's again.
class ModelsBack {
public:
    explicit ModelsBack(Agent& agent) : agent_(agent), models_(agent.spec().models) {}

    ModelsBack(const ModelsBack&) = delete;
    ModelsBack& operator=(const ModelsBack&) = delete;
    ModelsBack(ModelsBack&&) = delete;
    ModelsBack& operator=(ModelsBack&&) = delete;

    ~ModelsBack() {
        if (moved_) {
            agent_.use_models(models_);
        }
    }

    void move_to(std::string model) {
        moved_ = true;
        agent_.use_models({std::move(model)});
    }

    [[nodiscard]] bool moved() const { return moved_; }

private:
    Agent& agent_;
    std::vector<std::string> models_;
    bool moved_ = false;
};

// The judge's verdict, asked again after a cut or failed reply with a growing pause: never a
// failed run. Unset: Esc. An error: it never answered.
boost::asio::awaitable<std::optional<std::expected<Verdict, Failure>>>
verdict_of(Agent& agent,
           Judging& judging,
           const Pins& pins,
           const Evidence& evidence,
           Observer& observer) {
    std::expected<Verdict, Failure> verdict = std::unexpected(Failure{});
    auto pause = judging.judge_backoff;
    for (int attempt = 0; attempt < kJudgeTries && !agent.cancelled(); ++attempt) {
        if (attempt > 0 && judging.judge.cuts() == 0) { // a cut reply is no outage: no pause
            (void)co_await on_behalf(agent, sleep_for(pause));
            pause *= 2;
            if (agent.cancelled()) {
                break;
            }
        }
        auto judged = co_await on_behalf(
            agent,
            judging.judge.judge(
                pins.goal_with_user_lines(), pins.done_when, evidence, failover_notice(observer)));
        if (judged && *judged) {
            co_return std::move(*judged);
        }
        verdict = std::unexpected(judged ? judged->error() : Failure{.message = judged.error()});
        if (verdict.error().cause == Failure::Cause::human || judging.judge.cuts() >= kJudgeCuts) {
            break; // a key or a payment, or no room is enough: asking again changes nothing
        }
    }
    if (agent.cancelled()) {
        co_return std::nullopt;
    }
    co_return verdict;
}

// Beside a `met`: the gaps for tests the run bent to get there. Each file is asked about once in a
// run, so a judge or an agent that insists costs one round, not a loop.
boost::asio::awaitable<std::vector<std::string>> bent_gaps(Agent& agent,
                                                           Judging& judging,
                                                           const Pins& pins,
                                                           const Evidence& evidence,
                                                           std::set<std::string>& asked_about,
                                                           Observer& observer) {
    auto files = bent_tests(evidence.loosened);
    std::erase_if(files, [&](const std::string& f) { return !asked_about.insert(f).second; });
    if (!files.empty()) {
        files = (co_await on_behalf(agent, judging.evidence.there_before(files)))
                    .value_or(std::vector<std::string>{});
    }
    if (files.empty()) {
        co_return std::vector<std::string>{};
    }
    const auto diff = co_await on_behalf(agent, judging.evidence.diff_of(files));
    const auto change = rows_of(evidence.loosened, files) +
                        diff.value_or("(git does not show it)"); // empty for one git has never had
    const auto goal = pins.goal_with_user_lines();
    const auto sources = read_before(evidence, files);
    const auto answer = co_await on_behalf(
        agent, judging.judge.ask(bent_question(goal, sources, change), failover_notice(observer)));
    if (!answer || !*answer) {
        // The judge that said `met` a moment ago is gone: its verdict stands, and the report says
        // which checks the run loosened.
        co_return std::vector<std::string>{};
    }
    std::vector<std::string> gaps;
    for (const auto& file : unasked(**answer, files, goal, sources)) {
        // git's own header names the file; without it nobody sees what the test was before.
        const bool shown = diff && diff->contains(std::format(" b/{}\n", file));
        gaps.push_back(put_back(file, rows_of(evidence.loosened, {file}), shown));
    }
    co_return gaps;
}

// The proofs the judge named, kept beyond the evidence window. Returns how many items are newly
// proved.
std::size_t keep_proofs(CommandLog& log, const Pins& pins, const Verdict& verdict) {
    if (!pins.done_when.empty()) {
        log.keep_proofs_of(pins.done_when);
    }
    std::size_t fresh = 0;
    for (const auto& p : verdict.proved) {
        const auto item =
            p.item > 0 && p.item <= pins.done_when.size() ? pins.done_when[p.item - 1] : p.text;
        if (item.empty()) {
            continue;
        }
        fresh += log.prove(item, p.call) == CommandLog::Proved::first ? 1U : 0U;
    }
    return fresh;
}

} // namespace

void Watchdog::close(Sample now, std::size_t items) {
    const auto n = static_cast<double>(std::max<std::size_t>(items, 1));
    const auto wall = std::chrono::duration<double>(now.at - open_since_.at).count() / n;
    const auto spend = (now.spent - open_since_.spent) / n;
    for (std::size_t i = 0; i < std::max<std::size_t>(items, 1); ++i) {
        walls_.push_back(wall);
        spends_.push_back(spend);
    }
    open_since_ = now;
    scale_ = 1;
}

std::optional<std::string> Watchdog::overdue(Sample now) {
    if (walls_.size() < kMinClosed) {
        return std::nullopt;
    }
    const auto wall = std::chrono::duration<double>(now.at - open_since_.at).count();
    const auto spend = now.spent - open_since_.spent;
    const auto wall_median = median(walls_);
    const auto spend_median = median(spends_);
    const auto bound = kFactor * scale_;
    std::string why;
    if (wall_median > 0 && wall > bound * wall_median) {
        why = std::format("{:.0f}x the median wall time", wall / wall_median);
    } else if (spend_median > 0 && spend > bound * spend_median) {
        why = std::format("{:.0f}x the median spend", spend / spend_median);
    } else {
        return std::nullopt;
    }
    scale_ *= 2;
    return std::format("Watchdog: the open done-when items have taken {} of the {} items closed so "
                       "far. Stop and change approach.",
                       why,
                       walls_.size());
}

boost::asio::awaitable<RunResult>
drive(Agent& agent, Goal& goal, std::string prompt, Judging* judging, Observer& observer) {
    RunResult result;
    Ladder ladder;
    ModelsBack models(agent);
    std::optional<std::uint64_t> last_fingerprint;
    std::optional<std::uint64_t> wait_work; // Evidence::work() at the last wait
    int idle_waits = 0;                     // in a row, with no progress between them
    int waits = 0;          // since the work last moved, where the judge asked for one
    int all_waits = 0;      // in all, where the judge asked for one
    int last_waits = 0;     // in all, where the run would have ended
    std::string strong_try; // set while the strongest model has its one try: what came before
    std::string last_text;
    std::vector<std::string> last_gaps;
    int same_gaps = 0; // rounds in a row whose gaps were those of the round before
    bool talked = false;
    int answer_rounds = 0; // a question sent back
    int round = 0;         // of gaps sent back
    std::vector<std::string> sent_back;
    std::set<std::string> asked_about;    // tests the run bent
    std::optional<std::uint64_t> told_of; // what_stands() when the kept report was written
    int still = 0; // rounds in a row in which nothing landed: no change, proof, PR or plan step
    std::optional<std::uint64_t> last_landed;
    const auto sample = [judging, &agent] {
        // What it waited (CI, a review, a heavy slot) is no work on the item.
        return Watchdog::Sample{.at = judging->now() - agent.held(),
                                .spent = judging->spent ? judging->spent() : 0.0};
    };
    std::optional<Watchdog> watchdog;
    if (judging != nullptr) {
        watchdog.emplace(sample());
    }

    const auto conversation = judging == nullptr ? std::string{} : said_before(agent.history());
    // What the run delivers: a round that only answers a gap adds to the report, never replaces it.
    auto report =
        judging == nullptr ? Report{} : report_before_stop(agent.history(), goal.pins().goal);
    if (report.kept()) {
        told_of = 0; // before this run: nobody knows of what
    }
    // Esc, or a signal that ends lol like one: a report that was written is still delivered.
    const auto cancelled = [&] {
        result.status = RunResult::Status::cancelled;
        result.report = report.kept() ? report.text() : std::string{};
        return std::move(result);
    };
    const auto reported = [&report](std::string_view why) {
        return std::format("{}\n\n{}", report.text(), why);
    };
    for (;;) {
        auto end = co_await agent.run(std::move(prompt));
        if (end.status == TurnEnd::Status::cancelled) {
            report.add(std::move(end.text));
            co_return cancelled();
        }
        if (end.status == TurnEnd::Status::asked) {
            result.status = RunResult::Status::asked; // never judged: the answers come first
            co_return result;
        }
        if (end.status == TurnEnd::Status::failed) {
            result.status = RunResult::Status::failed;
            result.report = std::move(end.text);
            if (!report.kept()) { // written in this very turn, with more to do after it
                report = report_before_stop(agent.history(), goal.pins().goal);
            }
            if (report.kept()) {
                result.report += "\n\nReported before that:\n" + report.text();
            }
            result.cause = end.cause;
            co_return result;
        }
        if (!end.stopped || !report.kept()) {
            report.add(end.text);
        }
        result.report = report.text();
        if (judging == nullptr) {
            result.status = RunResult::Status::done;
            co_return result;
        }

        auto pins = goal.pins();
        pins.user_lines = agent.user_lines();
        // Esc during evidence or judging aborts them and ends the drive; a late verdict is dropped.
        auto collected = co_await on_behalf(
            agent, judging->evidence.collect(report.text(), judging->commands, pins.goal));
        if (agent.cancelled()) {
            co_return cancelled();
        }
        if (!collected) {
            result.status = RunResult::Status::failed;
            result.report = reported("lol: collecting evidence failed: " + collected.error());
            co_return result;
        }
        if (judging->running) {
            collected->running = judging->running();
        }
        collected->conversation = conversation;
        collected->sent_back = sent_back;
        if (judging->loosened && changed_something(*collected)) {
            auto rows = co_await on_behalf(agent, judging->loosened());
            if (agent.cancelled()) {
                co_return cancelled();
            }
            collected->loosened = rows ? std::move(*rows) : "unknown: " + rows.error();
        }
        if (judging->hosts && changed_something(*collected)) {
            auto line = co_await on_behalf(agent, judging->hosts());
            if (agent.cancelled()) {
                co_return cancelled();
            }
            collected->hosts = std::move(line).value_or(""); // the callback logs why
        }
        const auto& evidence = *collected;
        auto judged = co_await verdict_of(agent, *judging, pins, evidence, observer);
        if (!judged) {
            co_return cancelled();
        }
        if (!*judged) {
            // The work stands; only its proof is missing. A failed run would throw it away.
            result.status = RunResult::Status::deferred;
            result.report = reported(std::format(
                "Deferred: the judge gave no verdict ({}); the work above stands, but is not "
                "proven. Ask for the proof in this session, and nothing is done again.",
                judged->error().message));
            co_return result;
        }
        auto verdict = std::move(**judged);
        if (verdict.met) {
            auto gaps = co_await bent_gaps(agent, *judging, pins, evidence, asked_about, observer);
            if (agent.cancelled()) {
                co_return cancelled();
            }
            if (!gaps.empty()) {
                verdict.met = false;
                verdict.gaps = std::move(gaps);
                verdict.progress = verdict.progress_said = true;
            }
        }
        if (verdict.met && end.stopped && !report.kept()) {
            // Met or not, the user is owed a report, and all there is is why lol ended the turn.
            verdict = Verdict{.met = false, .gaps = {"there is no final report: " + end.text}};
        }
        if (const auto fresh = keep_proofs(judging->commands, pins, verdict); fresh > 0) {
            watchdog->close(sample(), fresh);
        }
        observer.on_judge(verdict);
        result.verdicts.push_back(verdict);
        if (verdict.met) {
            if (told_of && *told_of != what_stands(evidence)) {
                // What it reported first no longer holds, and what came after tells of parts: only
                // the model can write the one text the user needs.
                // Nobody judges what comes now, so nothing may be done now.
                if (auto whole = co_await agent.closing_report(std::string(kOneReport)); whole) {
                    report.rewrite(std::move(*whole));
                } else if (!agent.cancelled()) {
                    observer.on_notice(std::format("lol: no closing report ({}); the reports of "
                                                   "the run stand as they came",
                                                   whole.error()));
                }
            }
            result.report = with_all_sections(report.text());
            result.status = RunResult::Status::met;
            co_return result;
        }
        if (!end.stopped) {
            told_of = told_of.value_or(what_stands(evidence)); // before a wait, too
        }
        const auto fp = evidence.fingerprint();
        // Only the work counts the waits again: a server's new output, or a check run once more,
        // is no step towards the goal.
        if (const auto work = evidence.work(); wait_work != work) {
            waits = 0;
            wait_work = work;
        }
        // Waiting costs nothing, and what comes is the next turn. A server that is started again
        // and again brings news for ever, though: then the ladder takes over.
        idle_waits = !verdict.wait.value_or(false) || verdict.progress ? 0 : idle_waits + 1;
        if (verdict.wait.value_or(false) && idle_waits <= kIdleWaits && waits < kMostWaits &&
            all_waits < kWaitsInAll) {
            ++waits;
            ++all_waits;
            // For a while, longer each time it is still at work: a judge that took a server for a
            // suite would wait for ever.
            const auto longest = judging->end_wait * (1 << std::clamp(idle_waits - 1, 0, 3));
            prompt = co_await agent.news(Agent::Since::session, longest);
            if (agent.cancelled()) {
                agent.keep_unread(std::move(prompt));
                co_return cancelled();
            }
            if (prompt.empty() && agent.awaits(Agent::Since::session)) {
                // No reason to change approach, which is what a gap turn would ask for.
                prompt = kStillAtWork;
            }
            if (!prompt.empty()) {
                continue;
            }
        }
        if (!end.stopped) {
            report.stands(); // the judge sends it back for more: what comes now adds to it
        }
        keep_owed(verdict.gaps, pins);
        ++round;
        for (const auto& gap : verdict.gaps) {
            sent_back.push_back(std::format("round {}: {}", round, gap));
        }
        goal.set_gaps(verdict.gaps);
        if (verdict.answer && !changed_something(evidence)) {
            // A look it already took, taken again, answers nothing more.
            const bool looked = !evidence.commands.empty() &&
                                std::ranges::all_of(verdict.gaps, [&](const std::string& gap) {
                                    return asks_to_look(gap) && looked_there(gap, evidence);
                                });
            if (looked || ++answer_rounds > kAnswerRounds) {
                result.report = report.text();
                result.status = RunResult::Status::done;
                co_return result;
            }
            prompt = std::format("{}{}{}", gaps_turn(verdict.gaps), kUserWins, kAnswerKept);
            continue;
        }
        // No new fact, and the same words or the same gaps again: another round would bring the
        // same.
        const bool same = alike(verdict.gaps, last_gaps);
        same_gaps = same ? same_gaps + 1 : 0;
        const bool repeats = end.text == last_text || same;
        const bool stuck = last_fingerprint == fp && (repeats || talked);
        talked = last_fingerprint == fp; // one round of mere rewording may fix an answer
        last_text = end.text;
        last_gaps = verdict.gaps;
        last_fingerprint = fp;
        const auto landed =
            fnv1a(evidence.pr_states + evidence.ledger + evidence.status_yml, evidence.work());
        still = last_landed == landed ? still + 1 : 0;
        last_landed = landed;
        const auto strongest = judging->strongest ? judging->strongest() : std::string{};
        const bool one_more = !models.moved() && !strongest.empty() && strongest != agent.model();
        // Rung 3's promise: one strong try before a human hears of it. What runs beside this piece
        // goes on. `tried`: what came before, for the model and for the report if it fails too.
        // Returns the turn it starts with.
        const auto hand_over = [&](std::string tried) {
            models.move_to(strongest);
            ladder = Ladder{};
            strong_try = std::move(tried);
            observer.on_notice(std::format("lol: no progress; one more try on {}", strongest));
            return std::format("{}\n\nThe run got no further, so this piece now runs once more on "
                               "{}, the strongest model of the staff. What came before:\n{}",
                               gaps_turn(verdict.gaps),
                               strongest,
                               strong_try);
        };
        std::string why; // the run ends here
        // An item far slower than the run's others climbs as if nothing moved.
        const auto overdue = stuck ? std::optional<std::string>{} : watchdog->overdue(sample());
        // Progress is what changed, not what the judge says: a verdict without the field counts
        // only when its gaps moved, and the third round on the same gaps, or the third in which
        // nothing landed (a judge may word one gap anew each time), climbs whatever it says.
        const bool moved = (verdict.progress_said ? verdict.progress : !same) &&
                           same_gaps < kSameGapsClimb && still < kSameGapsClimb &&
                           !(same && still > 0) && !overdue;
        if (stuck && strong_try.empty()) {
            if (one_more) { // it only says that it is done: another model may do it
                prompt = hand_over(not_proven(verdict.gaps));
                continue;
            }
            why = not_proven(verdict.gaps);
        } else if (!strong_try.empty() && (stuck || !moved)) {
            // The strongest model had its one try (rung 3) and got no further either.
            why = std::format("{}\n- once more on {}: still open: {}",
                              strong_try,
                              agent.model(),
                              verdict.gaps.empty() ? std::string("(none named)")
                                                   : verdict.gaps.front());
        } else {
            strong_try.clear(); // it got somewhere: the ladder goes on as usual
            auto climb = ladder.next(verdict, moved, end.text);
            if (overdue && !climb.turn.empty()) {
                climb.turn += "\n" + *overdue;
            }
            if (climb.exhausted && one_more) {
                prompt = hand_over(std::move(climb.deferred));
                continue;
            }
            if (!climb.exhausted || climb.deferred.empty()) {
                prompt = std::move(climb.turn);
                prompt += kUserWins;
                prompt += same ? kCannotBeMet : std::string_view{};
                prompt += kMainWayIn;
                prompt += kReportKept;
                continue;
            }
            why = std::move(climb.deferred);
        }
        if (verdict.wait.value_or(true) && ++last_waits <= kIdleWaits) {
            // The judge did not say that nothing is needed from a command that still runs. Ending
            // would stop it in `lol -p`, so what it brings comes first; for a while, as a server
            // that keeps printing never reports.
            prompt = co_await agent.news(Agent::Since::run, judging->end_wait);
            if (agent.cancelled()) {
                agent.keep_unread(std::move(prompt));
                co_return cancelled();
            }
            if (!prompt.empty()) {
                continue;
            }
        }
        result.status = RunResult::Status::deferred;
        result.report = reported(why);
        co_return result;
    }
}

} // namespace lol::agent
