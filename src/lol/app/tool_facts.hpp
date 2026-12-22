#pragma once

#include "lol/provider/message.hpp"
#include "lol/ui/panel.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a finished tool call means to someone watching: its one line, whether the scrollback shows
// it, and the facts the status line counts. Read from the call and its result text alone, so a
// fact is only ever something a tool reported.
namespace lol::app {

// The call in a few words: `make test`, `src/x.cpp`. One line, as given.
[[nodiscard]] std::string call_summary(const provider::ToolCall& call);

// The commands of a `bash` call that delete, restore over, or publish something, as written:
// `git restore calc.py`, `rm -rf build`. It reads the command, not what a script in it does, and
// rather names one too many.
[[nodiscard]] std::vector<std::string> final_commands(const provider::ToolCall& call);

// `edit src/x.cpp +12 −3`, `bash make test (exit 2)`, `PR #12 merged`, with the full output. Of a
// longer command that worked, only its final_commands().
[[nodiscard]] ui::ToolLine tool_line_of(const provider::ToolCall& call,
                                        const provider::ToolResult& result);

// What a successful `edit` or `write` changed, as the lines of a diff; empty for any other call.
[[nodiscard]] std::string diff_of(const provider::ToolCall& call,
                                  const provider::ToolResult& result);

// The scrollback shows only what failed or changed state (10-ui § Scrollback).
[[nodiscard]] bool worth_showing(const provider::ToolCall& call,
                                 const provider::ToolResult& result);

struct PrEvent {
    int number = 0; // 0: the command did not say which, or of which repo
    bool merged = false;
    bool of_branch = false; // `gh pr merge` that names none: the PR of the branch checked out

    bool operator==(const PrEvent&) const = default;
};

// The pull requests opened or merged by `pr_write`, or by gh in bash (`gh pr create`, `gh pr
// merge`), in order. What a shell line hides is not guessed.
[[nodiscard]] std::vector<PrEvent> pr_events(const provider::ToolCall& call,
                                             const provider::ToolResult& result);

// The PR that a look at it (`pr`, `gh pr view`) says is merged. Nobody claims it with that: it can
// be anyone's.
[[nodiscard]] std::optional<int> seen_merged(const provider::ToolCall& call,
                                             const provider::ToolResult& result);

// Whether a `bash` call changed the files that checks run on, by a git verb that does (`merge`,
// `pull`, `restore`), `sed -i` or `patch`; and whether its own checks came after that (`git pull &&
// make test`) or before. What a script does inside is not seen.
enum class TreeChange : std::uint8_t { none, before_checks, after_checks };

[[nodiscard]] TreeChange tree_change(const provider::ToolCall& call);

// The paths a `bash` call gives to `git worktree add`, as it writes them.
[[nodiscard]] std::vector<std::string> opened_trees(const provider::ToolCall& call);

// Another branch may be checked out after it.
[[nodiscard]] bool changes_branch(const provider::ToolCall& call);

struct EditFact {
    std::string path;
    int added = 0;
    int removed = 0;
};

// The call begins the work: it edits, starts a worker, or makes a branch, a commit or a PR.
[[nodiscard]] bool changes_something(const provider::ToolCall& call);

// The file an `edit` or `write` changed, with the line counts it reported.
[[nodiscard]] std::optional<EditFact> edit_fact(const provider::ToolCall& call,
                                                const provider::ToolResult& result);

// One of the checks a run is verified by (a test, a build, a gate), and how it ended.
struct CheckFact {
    std::string command;       // `cd app && make test`, without where its output went
    std::optional<int> exit{}; // unset: the shell line hides it (`make test || true`)

    bool operator==(const CheckFact&) const = default;
};

// The checks `call` ran, or may have run, in order.
[[nodiscard]] std::vector<CheckFact> check_facts(const provider::ToolCall& call,
                                                 const provider::ToolResult& result);

} // namespace lol::app
