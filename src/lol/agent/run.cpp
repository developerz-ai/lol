#include "lol/agent/run.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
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
// progress, is no endless run either.
constexpr int kMostWaits = 2 * kIdleWaits;

} // namespace

boost::asio::awaitable<RunResult>
drive(Agent& agent, Goal& goal, std::string prompt, Judging* judging, Observer& observer) {
    RunResult result;
    Ladder ladder;
    std::optional<std::uint64_t> last_fingerprint;
    int idle_waits = 0; // in a row, with no progress between them
    int waits = 0;      // in all, where the judge asked for one
    int last_waits = 0; // in all, where the run would have ended
    std::string last_text;
    std::vector<std::string> last_gaps;
    bool talked = false;

    const auto conversation = judging == nullptr ? std::string{} : said_before(agent.history());
    for (;;) {
        auto end = co_await agent.run(std::move(prompt));
        if (end.status == TurnEnd::Status::cancelled) {
            result.status = RunResult::Status::cancelled;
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
        std::expected<Verdict, Failure> verdict = std::unexpected(Failure{});

        for (int attempt = 0; attempt < 2 && !verdict && !agent.cancelled(); ++attempt) {
            // One retry: a judge that answered prose instead of JSON usually complies next time.
            auto judged = co_await on_behalf(
                agent, judging->judge.judge(pins.goal, pins.done_when, evidence));
            if (judged) {
                verdict = std::move(*judged);
            } else {
                verdict = std::unexpected(Failure{.message = judged.error()});
            }
        }
        if (agent.cancelled()) {
            result.status = RunResult::Status::cancelled;
            co_return result;
        }
        if (!verdict) {
            result.status = RunResult::Status::failed;
            result.report =
                end.text + "\n\nlol: the judge failed twice: " + verdict.error().message;
            result.cause = verdict.error().cause;
            co_return result;
        }
        observer.on_judge(*verdict);
        result.verdicts.push_back(*verdict);
        if (verdict->met) {
            result.report = with_all_sections(std::move(result.report));
            result.status = RunResult::Status::met;
            co_return result;
        }
        // Waiting costs nothing, and what comes is the next turn. A server that is started again
        // and again brings news for ever, though: then the ladder takes over.
        idle_waits = !verdict->wait.value_or(false) || verdict->progress ? 0 : idle_waits + 1;
        if (verdict->wait.value_or(false) && idle_waits <= kIdleWaits && waits < kMostWaits) {
            ++waits;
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
        goal.set_gaps(verdict->gaps);
        // No new fact, and the same words or the same gaps again: another round would bring the
        // same.
        const auto fp = evidence.fingerprint();
        const bool repeats = end.text == last_text || verdict->gaps == last_gaps;
        const bool stuck = last_fingerprint == fp && (repeats || talked);
        talked = last_fingerprint == fp; // one round of mere rewording may fix an answer
        last_text = end.text;
        last_gaps = verdict->gaps;
        last_fingerprint = fp;
        std::string why; // the run ends here
        if (stuck) {
            why = not_proven(verdict->gaps);
        } else {
            auto climb = ladder.next(*verdict, verdict->progress, end.text);
            if (!climb.exhausted || climb.deferred.empty()) {
                prompt = std::move(climb.turn);
                continue;
            }
            why = std::move(climb.deferred);
        }
        if (verdict->wait.value_or(true) && ++last_waits <= kIdleWaits) {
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
