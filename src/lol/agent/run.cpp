#include "lol/agent/run.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <array>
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
        "test, a URL or a PR state. Call it first; call again to refine. The judge holds you to "
        "this list after every turn.";
    tool.def.schema = items_schema("one checkable item each");
    tool.run = [&goal](const provider::ToolCall& call, const CallContext& /*ctx*/) {
        return ready(record_done_when(goal, call));
    };
    return tool;
}

bool is_final_report(std::string_view text) {
    return missing_report_sections(text).empty();
}

std::vector<std::string_view> missing_report_sections(std::string_view report) {
    constexpr std::array kRequired = {
        std::string_view{"Changed:"},
        std::string_view{"Verified:"},
        std::string_view{"Deferred:"},
        std::string_view{"Next:"},
    };
    std::vector<std::string_view> missing;
    for (auto s : kRequired) {
        if (report.find(s) == std::string_view::npos) {
            missing.push_back(s.substr(0, s.size() - 1));
        }
    }
    return missing;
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

} // namespace

boost::asio::awaitable<RunResult>
drive(Agent& agent, Goal& goal, std::string prompt, Judging* judging, Observer& observer) {
    RunResult result;
    Ladder ladder;
    std::optional<std::uint64_t> last_fingerprint;
    std::string last_text;
    std::vector<std::string> last_gaps;
    bool talked = false;
    int shape_nudges = 0;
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

        // The report shape is checked by lol, not the judge: a cheap deterministic nudge.
        if (auto missing = missing_report_sections(end.text);
            !missing.empty() && shape_nudges < kReportShapeNudges) {
            ++shape_nudges;
            std::string names;
            for (auto m : missing) {
                names += names.empty() ? std::string(m) : ", " + std::string(m);
            }
            prompt = std::format(
                "Your final message is missing the report sections: {}. Rewrite the final report "
                "in the shape from the system prompt (Changed, Verified with the commands and "
                "results, Deferred — \"none\" if none — and Next). Run anything you have not "
                "verified first.",
                names);
            continue;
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
            result.status = RunResult::Status::met;
            co_return result;
        }
        const auto fp = evidence.fingerprint();
        goal.set_gaps(verdict->gaps);
        // No new fact, and the same words or the same gaps again: another round would bring the
        // same.
        const bool repeats = end.text == last_text || verdict->gaps == last_gaps;
        const bool stuck = last_fingerprint == fp && (repeats || talked);
        talked = last_fingerprint == fp; // one round of mere rewording may fix an answer
        last_text = end.text;
        last_gaps = verdict->gaps;
        if (stuck) {
            result.status = RunResult::Status::deferred;
            result.report = end.text + "\n\n" + not_proven(verdict->gaps);
            co_return result;
        }
        last_fingerprint = fp;
        const bool progress = verdict->progress;
        auto climb = ladder.next(*verdict, progress, end.text);
        if (climb.exhausted) {
            result.status = RunResult::Status::deferred;
            result.report = end.text + "\n\n" + climb.deferred;
            co_return result;
        }
        prompt = std::move(climb.turn);
    }
}

} // namespace lol::agent
