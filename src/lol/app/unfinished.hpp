#pragma once

#include "lol/agent/ask.hpp"
#include "lol/agent/commands.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/app/run_facts.hpp"
#include "lol/app/sent.hpp"
#include "lol/app/so_far.hpp"
#include "lol/guards/user_work.hpp"
#include "lol/tools/state.hpp"

#include <cstdint>
#include <optional>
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
    std::string model; // what its command's `model:` names; empty = the session's
    PlanProgress plan{};
    bool judged = true;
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

    bool operator==(const Unfinished&) const = default;
};

// `/goal x` is a new goal, and so is a command; the same words without it are part of the run that
// is open.
[[nodiscard]] inline bool adds_to_open_run(const agent::Invocation& said) {
    return said.kind == agent::Invocation::Kind::goal && said.name.empty();
}

// What lol.db keeps about a session's work besides its messages (sessions.run_json).
struct WorkState {
    std::optional<Unfinished> run;
    std::vector<tools::TodoItem> todo;
    Sent sent{}; // what the stored messages were last sent behind
};

[[nodiscard]] std::string to_json(const WorkState& state);
// Text that does not parse is an empty state: the session still resumes as a conversation.
[[nodiscard]] WorkState work_state_from(std::string_view json);

// The user turn that goes on with a run in this lol: what the user typed since it stopped.
[[nodiscard]] std::string after_stop(const Unfinished& run, std::string_view line);
// The same after a resume, when the model may have lost the goal and the workspace may have
// moved. `line` may be empty.
[[nodiscard]] std::string after_resume(const Unfinished& run, std::string_view line);

} // namespace lol::app
