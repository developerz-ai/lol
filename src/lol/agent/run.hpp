#pragma once

#include "lol/agent/compact.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/report.hpp"
#include "lol/agent/toolset.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

// The goal state of one judged run (`/goal`, `/feature`, `-p`): what `done_when` recorded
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

// `done_when {items: [string]}` → `recorded N items` (contracts § 3). Where nobody judges it
// records nothing and says so: it is offered all the same, as another tool block would be another
// cached prefix, and the whole conversation new at each `/goal` typed in one.
[[nodiscard]] LocalTool done_when_tool(Goal& goal, bool judged = true);

// No try, no model and no wait gets past it.
[[nodiscard]] constexpr bool needs_person(Failure::Cause cause) {
    return cause == Failure::Cause::human || cause == Failure::Cause::machine;
}

struct RunResult {
    enum class Status {
        done,      // unjudged run ended its turn
        met,       // the judge said met
        deferred,  // the ladder ran out: report ends with `Deferred: …`
        cancelled, // Esc
        asked,     // main asked with nobody at the keyboard: the run waits for the answers
        failed     // provider or judge error, with the reason in `report`
    };

    Status status = Status::done;
    // Of a failed run, and of a deferred one whose judge only a person can bring back: that is why
    // it has no proof, and `report` still says what was done.
    Failure::Cause cause = Failure::Cause::other;
    std::string why; // with a cause: the words for it, which `report` holds somewhere, too
    std::string report;
    std::vector<Verdict> verdicts;
};

// Spend and wall time per closed done-when item (03 § Watchdog): the gap turn names an item that
// takes far more than the run's median, whatever progress the judge sees. Not thread-safe: drive()
// owns it.
class Watchdog {
public:
    struct Sample {
        std::chrono::steady_clock::time_point at{};
        double spent = 0; // USD so far
    };

    static constexpr std::size_t kMinClosed = 2; // a median of fewer says nothing
    static constexpr double kFactor = 3.0;       // "far above"

    explicit Watchdog(Sample start) : open_since_(start) {}

    // `items` closed at `now` (one verdict may prove several): what they took is shared out
    // evenly and joins the closed ones; the next starts now.
    void close(Sample now, std::size_t items = 1);
    // The open item is past kFactor × the median (wall time or spend); once per doubling after
    // that, so one slow item is not named every round. Says how far, or nothing.
    [[nodiscard]] std::optional<std::string> overdue(Sample now);

    [[nodiscard]] std::size_t closed() const { return walls_.size(); }

private:
    Sample open_since_;
    double scale_ = 1;          // doubles each time the open item is named
    std::vector<double> walls_; // seconds per closed item
    std::vector<double> spends_;
};

struct Judging {
    Judge& judge;
    EvidenceCollector& evidence;
    CommandLog& commands;
    // What the run has reported so far. Whoever stores the run hands it in again when that goes on,
    // and reads it on drive()'s strand, or after it. Null: drive() keeps its own.
    Report* report = nullptr;
    // What works or has ended in the background when the agent reports; the judge is told.
    std::function<std::vector<std::string>()> running{};
    // Did the user type something that no round has read yet? Asked at a `met`, where the run would
    // end without it; unset: a line that late is the next message (the REPL).
    std::function<bool()> user_waits{};
    // What the run did so far to the checks that grade it, a row each (Evidence::loosened). Asked
    // before each verdict of a run that changed something.
    std::function<boost::asio::awaitable<std::string>()> loosened{};
    // The hosts it put into the code so far (Evidence::hosts), asked for beside that.
    std::function<boost::asio::awaitable<std::string>()> hosts{};
    // The data files in the checkout that changed since the run began, a row each
    // (Evidence::data). Asked before every verdict: one that git ignores is in no diff.
    std::function<boost::asio::awaitable<std::string>()> data{};
    // The run's commits that no remote has (Evidence::unpushed). Asked before every verdict: what
    // was only committed is in the diff all the same.
    std::function<boost::asio::awaitable<std::string>()> unpushed{};
    // The run's checks, held against the files as they are now, whoever changed them
    // (Evidence::checks). Asked before each verdict.
    std::function<boost::asio::awaitable<std::vector<CheckFact>>()> checks{};
    // How long the first wait for what still runs lasts, each one after it twice as long: one that
    // keeps printing and never reports (a server) would hold the run for ever.
    std::chrono::milliseconds end_wait{std::chrono::minutes{10}};
    // A judge whose provider fails is asked again after this, doubling, kJudgeTries times in all;
    // one whose reply holds no verdict, or was cut, at once, the cut one with more room
    // (Judge::cuts). A judge that cannot answer defers the run, never fails it.
    std::chrono::milliseconds judge_backoff{std::chrono::seconds{2}};
    // The staff's strongest model: a piece that ran out of rungs goes to it once before it is
    // deferred (ladder rung 3, 03 § The escalation ladder). Empty or unset: none.
    std::function<std::string()> strongest{};
    // What the run has spent so far, in USD (the watchdog); unset: wall time alone.
    std::function<double()> spent{};
    std::function<std::chrono::steady_clock::time_point()> now{&std::chrono::steady_clock::now};
};

inline constexpr int kJudgeTries = 5;
inline constexpr int kJudgeCuts = 3; // replies cut in a row: more room did not help
// Rounds in a row on the same gaps, or in which nothing landed (no change, no proof, no PR), after
// which the ladder climbs, whatever the judge says.
inline constexpr int kSameGapsClimb = 2;

// Drives an agent to a verdict: end_turn → evidence → judge → gaps (+ ladder rung) as the next
// user turn, until met, the ladder is exhausted, Esc, or a hard error. Without `judging` it is
// one plain run.
[[nodiscard]] boost::asio::awaitable<RunResult>
drive(Agent& agent, Goal& goal, std::string prompt, Judging* judging, Observer& observer);

} // namespace lol::agent
