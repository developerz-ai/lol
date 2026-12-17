#pragma once

#include "lol/agent/compact.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/toolset.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

// The goal state of one judged run (`/feature`, a plain goal, `-p`): what `done_when` recorded
// and what the judge last said. Shared by the done_when tool and the driver.
class Goal {
public:
    explicit Goal(std::string text) { pins_.goal = std::move(text); }

    void set_done_when(std::vector<std::string> items);
    void set_gaps(std::vector<std::string> gaps);
    [[nodiscard]] Pins pins() const;

private:
    mutable std::mutex mu_;
    Pins pins_;
};

// `done_when {items: [string]}` → `recorded N items` (contracts § 3).
[[nodiscard]] LocalTool done_when_tool(Goal& goal);

// Sections of the final-report shape (prompts/system.md § Communicating) that every report
// carries; Root cause, PRs and Decisions are conditional and not checked.
[[nodiscard]] std::vector<std::string_view> missing_report_sections(std::string_view report);

// A report that lacks some of them says so: "Next: not stated". Asking the model for them starts
// it working again on a task that is done. A plain answer stays as it is.
[[nodiscard]] std::string with_all_sections(std::string report);

struct RunResult {
    enum class Status {
        done,      // unjudged run ended its turn
        met,       // the judge said met
        deferred,  // the ladder ran out: report ends with `Deferred: …`
        cancelled, // Esc
        failed     // provider or judge error, with the reason in `report`
    };

    Status status = Status::done;
    Failure::Cause cause = Failure::Cause::other; // of a failed run
    std::string report;
    std::vector<Verdict> verdicts;
};

struct Judging {
    Judge& judge;
    EvidenceCollector& evidence;
    CommandLog& commands;
    // What works or has ended in the background when the agent reports; the judge is told.
    std::function<std::vector<std::string>()> running{};
    // Before a run would end, how long each wait for the commands it started lasts: one that keeps
    // printing and never reports (a server) would hold it for ever.
    std::chrono::milliseconds end_wait{std::chrono::minutes{10}};
};

// Drives an agent to a verdict: end_turn → evidence → judge → gaps (+ ladder rung) as the next
// user turn, until met, the ladder is exhausted, Esc, or a hard error. Without `judging` it is
// one plain run.
[[nodiscard]] boost::asio::awaitable<RunResult>
drive(Agent& agent, Goal& goal, std::string prompt, Judging* judging, Observer& observer);

} // namespace lol::agent
