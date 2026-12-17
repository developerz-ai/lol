#pragma once

#include "lol/provider/message.hpp"
#include "lol/ui/panel.hpp"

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

// The scrollback shows only what failed or changed state (10-ui § Scrollback).
[[nodiscard]] bool worth_showing(const provider::ToolCall& call,
                                 const provider::ToolResult& result);

struct PrEvent {
    int number = 0; // 0: the command did not say which
    bool merged = false;

    bool operator==(const PrEvent&) const = default;
};

// A pull request opened or merged by `pr_write`, or by `gh pr create` / `gh pr merge` in bash.
[[nodiscard]] std::optional<PrEvent> pr_event(const provider::ToolCall& call,
                                              const provider::ToolResult& result);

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

// `make test (exit 0)` when `call` ran one of the checks a run is verified by (a test, a build, a
// gate); nullopt for any other command.
[[nodiscard]] std::optional<std::string> check_fact(const provider::ToolCall& call,
                                                    const provider::ToolResult& result);

} // namespace lol::app
