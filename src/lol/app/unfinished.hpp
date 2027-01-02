#pragma once

#include "lol/agent/ask.hpp"
#include "lol/agent/commands.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/app/run_facts.hpp"
#include "lol/app/sent.hpp"
#include "lol/app/so_far.hpp"
#include "lol/config/scrub.hpp"
#include "lol/guards/user_work.hpp"
#include "lol/provider/message.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/state.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// A run that has not finished: paused by Esc, stopped by an error or a cap, or cut by a crash.
// One state for both ways back into it: the next plain line here, or a resume (04 § /resume).
struct Unfinished {
    std::string goal; // what the judge holds the run to, whatever was typed since
    std::vector<std::string> done_when;
    std::vector<std::string> gaps;
    std::string report{}; // what it had delivered or still owes the user (agent::Report::text)
    std::string model;    // what its command's `model:` names; empty = the session's
    PlanProgress plan{};
    bool judged = true;
    // A repo's command or a skill of the user's: its turn ends as a message's does, and it may ask
    // at any time. False: one of lol's own runs, held until its report.
    bool as_message = false;
    // Waits for a line: the user pressed Esc, or a cap was reached. Otherwise a resume goes on
    // by itself.
    bool paused = false;
    // What was uncommitted when it first started, however often it stops; unset until it did.
    std::optional<guards::UserWork> user_work{};
    std::string start_commit{};             // what its changes are measured from
    std::int64_t started_at = 0;            // when, in ns since the epoch; 0: not known
    std::string stop_commit{};              // HEAD when it stopped; empty: not known
    std::vector<agent::Decision> decided{}; // the picks at its start, kept when it goes on
    std::vector<agent::PrEntry> prs{};      // its PR ledger (09 § 4): a resume goes on with it
    // main's first change came: the start phase is over, and `ask` is refused (decision 017).
    bool begun = false;
    // It stopped to ask with nobody at the keyboard: the next line holds the answers.
    bool asked = false;
    SoFar so_far{}; // for its last report
    // WorkState::under_way, of the lol that was closed. Not kept with the run: the line that goes
    // on with it names them.
    std::vector<std::string> under_way{};

    bool operator==(const Unfinished&) const = default;
};

// `/goal x` is a new goal, and so is a command; the same words without it are part of the run that
// is open.
[[nodiscard]] inline bool adds_to_open_run(const agent::Invocation& said) {
    return said.kind == agent::Invocation::Kind::plain;
}

// How the last run or message of a session ended, as the screen showed it: who takes the session up
// again sees it under the banner (10 § Done report).
struct LastReport {
    std::string report{};            // markdown; empty: what main said last is all of it
    std::vector<std::string> rows{}; // what lol measured, without colours

    bool operator==(const LastReport&) const = default;
};

// What lol.db keeps about a session's work besides its messages (sessions.run_json).
struct WorkState {
    std::optional<Unfinished> run;
    // The plain line at work; empty = none. No resume takes it up: it only knows that lol went away
    // in the middle of it, and another lol here that this one is at work.
    std::string message{};
    // What was the user's at the last line, for the next one (agent::carried); a run has its own.
    std::optional<guards::UserWork> user_work{};
    std::vector<tools::TodoItem> todo{};
    // main's calls that may have changed something and have no result yet (call_line): after a kill
    // nobody else knows of them, as a step is stored once it is over.
    std::vector<std::string> under_way{};
    Sent sent{};            // what the stored messages were last sent behind
    bool estimated = false; // part of what the session used is lol's own count
    LastReport last{};
    std::string plan{}; // the directory of one the session wrote and has not built: for /feature
    tools::forge::ReviewsKept reviews{}; // PRs that wait for a person's review
};

[[nodiscard]] std::string to_json(const WorkState& state);
// Text that does not parse is an empty state: the session still resumes as a conversation.
[[nodiscard]] WorkState work_state_from(std::string_view json);

// What cut a plain line off.
enum class CutOff : std::uint8_t {
    esc,
    closed, // lol is gone, and what it had started with it
    failed,
};

// What the conversation says where a plain line was cut off: the next one is only the next message,
// and the model has to know that the last is not done. `under_way`: WorkState's.
[[nodiscard]] std::string cut_off_note(CutOff by, std::span<const std::string> under_way = {});

// A call as WorkState::under_way names it, `bash {"command":"gh pr create …"}`; empty for one that
// changes nothing, which can simply be sent again.
[[nodiscard]] std::string call_line(const provider::ToolCall& call,
                                    const config::Scrubber& scrubber);

// The user turn that goes on with a run in this lol: what the user typed since it stopped.
[[nodiscard]] std::string after_stop(const Unfinished& run, std::string_view line);
// The same after a resume, when the model may have lost the goal and the workspace may have
// moved. `line` may be empty, and so may `rules`: run_rules() for a conversation without them.
[[nodiscard]] std::string
after_resume(const Unfinished& run, std::string_view line, std::string_view rules = {});

} // namespace lol::app
