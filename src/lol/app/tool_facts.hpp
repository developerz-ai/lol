#pragma once

#include "lol/provider/message.hpp"
#include "lol/ui/panel.hpp"

#include <functional>
#include <map>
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

// The text of the shell scripts a line runs, by their paths as scripts_run() has them.
using Scripts = std::map<std::string, std::string, std::less<>>;

// The files a `bash` call may run as shell scripts (`./ci.sh`, `sh tools/ci.sh`), seen from the
// directory the line begins in.
[[nodiscard]] std::vector<std::string> scripts_run(const provider::ToolCall& call);

// The directories the commands of a `bash` call run in, and those of them it runs a check in, seen
// from the one the line begins in (empty).
[[nodiscard]] std::vector<std::string> dirs_worked_in(const provider::ToolCall& call);
[[nodiscard]] std::vector<std::string> dirs_checked_in(const provider::ToolCall& call,
                                                       const Scripts& scripts = {});

// The paths a `bash` call gives to `git worktree add`, as it writes them.
[[nodiscard]] std::vector<std::string> opened_trees(const provider::ToolCall& call);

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

// The same for each file, those of a replace over many (`edit {paths}`) by name: the lines of all
// are at the first, as the call counts them together. Of more than it names, the glob stands for
// the rest.
[[nodiscard]] std::vector<EditFact> edited_files(const provider::ToolCall& call,
                                                 const provider::ToolResult& result);

// A person sees the file as a page, or on one: markup, a style, a component, a script that is
// served as it is. Not a test's, nor a document's.
[[nodiscard]] bool on_a_page(std::string_view path);

// `make test 2>&1` → `make test`: where the output went is no part of the command's name.
[[nodiscard]] std::string without_redirects(std::string_view command);

// One of the checks a run is verified by (a test, a build, a gate), and how it ended.
struct CheckFact {
    std::string command;       // `cd app && make test`, without where its output went
    std::optional<int> exit{}; // unset: the shell line hides it, or the script it runs does
    std::string hidden_by{};   // and how: `make test || true`
    bool suite = false;        // a gate, a build or a whole suite, not one test out of it
    bool absent = false;       // red because its runner is not installed: nothing was checked
    // Nothing else on the line that may change a file ran before the last of its checks, or after
    // the first of them.
    bool first = true;
    bool last = true;
    std::vector<std::string> dirs{}; // it ran in, as dirs_checked_in() has them
};

// The checks `call` ran, or may have run, in order; a script that runs one is one. `shown` names a
// directory of the line (empty: the one it began in) for the reader; without it they are as the
// line has them.
[[nodiscard]] std::vector<CheckFact>
check_facts(const provider::ToolCall& call,
            const provider::ToolResult& result,
            const std::function<std::string(const std::string&)>& shown = {},
            const Scripts& scripts = {});

// The last thing the line ran that may be a check, when lol does not know it as one: `./accept`.
// Not what only looks, moves files or talks to somebody. Nothing when a check came after it on the
// line, or when nobody can tell how it ended.
[[nodiscard]] std::optional<CheckFact>
other_run(const provider::ToolCall& call,
          const provider::ToolResult& result,
          const std::function<std::string(const std::string&)>& shown = {},
          const Scripts& scripts = {});

} // namespace lol::app
