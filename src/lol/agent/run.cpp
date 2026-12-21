#include "lol/agent/run.hpp"

#include "lol/agent/failover.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>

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

constexpr std::array<std::string_view, 4> kRequired{"Changed", "Verified", "Deferred", "Next"};

// "Changed: …" anywhere, "1. **Changed**: …", or the word alone on its line ("## Changed").
// Generous: a report that is missed makes `-p` wait for a server it left running. Not
// `Last-Changed:`.
bool has_section(std::string_view report, std::string_view name) {
    constexpr std::string_view kMarks = " \t\r*_";
    for (auto at = report.find(name); at != report.npos; at = report.find(name, at + 1)) {
        const char before = at == 0 ? '\n' : report[at - 1];
        if (before == '-' || std::isalpha(static_cast<unsigned char>(before)) != 0) {
            continue;
        }
        const auto next = report.find_first_not_of(kMarks, at + name.size());
        if (next != report.npos && report[next] == ':') {
            return true;
        }
        const auto line = report.rfind('\n', at) + 1; // npos + 1 = 0: the first line
        const bool first =
            report.substr(line, at - line).find_first_not_of(" \t#*_-") == report.npos;
        if (first && (next == report.npos || report[next] == '\n')) {
            return true;
        }
    }
    return false;
}

} // namespace

bool is_final_report(std::string_view text) {
    return has_section(text, "Changed") && has_section(text, "Verified");
}

std::vector<std::string_view> missing_report_sections(std::string_view report) {
    std::vector<std::string_view> missing;
    for (auto s : kRequired) {
        if (!has_section(report, s)) {
            missing.push_back(s);
        }
    }
    return missing;
}

std::string with_all_sections(std::string report) {
    if (report.find_first_not_of(" \t\r\n") == std::string::npos) {
        return "Done; the model wrote no report.";
    }
    if (!is_final_report(report)) {
        return report;
    }
    for (const auto section : missing_report_sections(report)) {
        report += std::format("\n{}: not stated", section);
    }
    return report;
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
        if (attempt > 0) {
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
        if (verdict.error().cause == Failure::Cause::human) {
            break; // a key or a payment: asking again changes nothing until a person acts
        }
    }
    if (agent.cancelled()) {
        co_return std::nullopt;
    }
    co_return verdict;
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
    const auto sample = [judging] {
        return Watchdog::Sample{.at = judging->now(),
                                .spent = judging->spent ? judging->spent() : 0.0};
    };
    std::optional<Watchdog> watchdog;
    if (judging != nullptr) {
        watchdog.emplace(sample());
    }

    const auto conversation = judging == nullptr ? std::string{} : said_before(agent.history());
    for (;;) {
        auto end = co_await agent.run(std::move(prompt));
        if (end.status == TurnEnd::Status::cancelled) {
            result.status = RunResult::Status::cancelled;
            co_return result;
        }
        if (end.status == TurnEnd::Status::asked) {
            result.status = RunResult::Status::asked; // never judged: the answers come first
            co_return result;
        }
        if (end.status == TurnEnd::Status::failed) {
            result.status = RunResult::Status::failed;
            result.report = std::move(end.text);
            result.cause = end.cause;
            co_return result;
        }
        result.report = end.text;
        if (judging == nullptr) {
            result.status = RunResult::Status::done;
            co_return result;
        }

        auto pins = goal.pins();
        pins.user_lines = agent.user_lines();
        // Esc during evidence or judging aborts them and ends the drive; a late verdict is dropped.
        auto collected = co_await on_behalf(
            agent, judging->evidence.collect(end.text, judging->commands, pins.goal));
        if (agent.cancelled()) {
            result.status = RunResult::Status::cancelled;
            co_return result;
        }
        if (!collected) {
            result.status = RunResult::Status::failed;
            result.report = end.text + "\n\nlol: collecting evidence failed: " + collected.error();
            co_return result;
        }
        if (judging->running) {
            collected->running = judging->running();
        }
        collected->conversation = conversation;
        const auto& evidence = *collected;
        auto judged = co_await verdict_of(agent, *judging, pins, evidence, observer);
        if (!judged) {
            result.status = RunResult::Status::cancelled;
            co_return result;
        }
        if (!*judged) {
            // The work stands; only its proof is missing. A failed run would throw it away.
            result.status = RunResult::Status::deferred;
            result.report = std::format(
                "{}\n\nDeferred: the judge gave no verdict after {} tries ({}); the work above is "
                "not proven. Run the goal again to have it judged.",
                end.text,
                kJudgeTries,
                judged->error().message);
            co_return result;
        }
        auto verdict = std::move(**judged);
        if (const auto fresh = keep_proofs(judging->commands, pins, verdict); fresh > 0) {
            watchdog->close(sample(), fresh);
        }
        observer.on_judge(verdict);
        result.verdicts.push_back(verdict);
        if (verdict.met) {
            result.report = with_all_sections(std::move(result.report));
            result.status = RunResult::Status::met;
            co_return result;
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
            // For a while: a judge that took a server for a suite would wait for ever.
            prompt = co_await agent.news(Agent::Since::session, judging->end_wait);
            if (agent.cancelled()) {
                agent.keep_unread(std::move(prompt));
                result.status = RunResult::Status::cancelled;
                co_return result;
            }
            if (!prompt.empty()) {
                continue;
            }
        }
        goal.set_gaps(verdict.gaps);
        // No new fact, and the same words or the same gaps again: another round would bring the
        // same.
        const bool same = verdict.gaps == last_gaps;
        same_gaps = same ? same_gaps + 1 : 0;
        const bool repeats = end.text == last_text || same;
        const bool stuck = last_fingerprint == fp && (repeats || talked);
        talked = last_fingerprint == fp; // one round of mere rewording may fix an answer
        last_text = end.text;
        last_gaps = verdict.gaps;
        last_fingerprint = fp;
        std::string why; // the run ends here
        // An item far slower than the run's others climbs as if nothing moved.
        const auto overdue = stuck ? std::optional<std::string>{} : watchdog->overdue(sample());
        // Progress is what changed, not what the judge says: a verdict without the field counts
        // only when its gaps moved, and the third round on the same gaps climbs whatever it says.
        const bool moved = (verdict.progress_said ? verdict.progress : !same) &&
                           same_gaps < kSameGapsClimb && !overdue;
        if (stuck) {
            why = not_proven(verdict.gaps);
        } else if (!strong_try.empty() && !moved) {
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
            const auto strongest = judging->strongest ? judging->strongest() : std::string{};
            if (climb.exhausted && !models.moved() && !strongest.empty() &&
                strongest != agent.model()) {
                // Rung 3's promise: one strong try before a human hears of it. What runs beside
                // this piece goes on.
                models.move_to(strongest);
                ladder = Ladder{};
                strong_try = climb.deferred;
                observer.on_notice(std::format(
                    "lol: no progress after every rung; one more try on {}", strongest));
                prompt = std::format("{}\n\nEvery escalation rung ran out without progress, so "
                                     "this piece now runs once more on {}, the strongest model of "
                                     "the staff. What was tried:\n{}",
                                     gaps_turn(verdict.gaps),
                                     strongest,
                                     climb.deferred);
                continue;
            }
            if (!climb.exhausted || climb.deferred.empty()) {
                prompt = std::move(climb.turn);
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
                result.status = RunResult::Status::cancelled;
                co_return result;
            }
            if (!prompt.empty()) {
                continue;
            }
        }
        result.status = RunResult::Status::deferred;
        result.report = end.text + "\n\n" + why;
        co_return result;
    }
}

} // namespace lol::agent
