#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A shell line of a `bash` call taken apart: its commands, and how each one ended, as far as the
// line's one exit code and its output tell. It reads what models write, not all of bash: what it
// cannot tell stays unknown.
namespace lol::app {

// What stands between a command and the next one.
enum class Then : std::uint8_t {
    end,        // nothing: the line is over
    next,       // `;` or a new line
    if_ok,      // `&&`
    if_failed,  // `||`
    pipe,       // `|`
    background, // `&`
};

struct Command {
    std::string_view text; // as written
    Then then = Then::next;
    std::size_t opens = 0;  // the `(` before it: each starts a shell of its own
    std::size_t runs = 0;   // those of them that stand in it: `$(`, `<(`
    std::size_t closes = 0; // the `)` behind it, before `then`
};

// The simple commands of `line`, in order; the views point into it.
[[nodiscard]] std::vector<Command> commands_of(std::string_view line);

using Words = std::vector<std::string>;

// The words of one simple command, quotes resolved.
[[nodiscard]] Words words_of(std::string_view command);

// `words` from the program they run on: past `A=1`, `sudo -u x`, `timeout 5m`, `if`, `xargs -n 1`
// and the like.
[[nodiscard]] std::span<const std::string> program_of(std::span<const std::string> words);

// What `program` (git, gh) is told to do in a command, past the options before its verb: `gh -R o/r
// pr merge 7` → `pr merge 7`. Empty for another program.
[[nodiscard]] std::span<const std::string> told(std::span<const std::string> words,
                                                std::string_view program);

[[nodiscard]] bool starts(std::span<const std::string> words,
                          std::initializer_list<std::string_view> with);

// The number that is all of `text`.
[[nodiscard]] std::optional<int> number(std::string_view text);

// What a bash call printed, without the `exit=0 (3 ms)` the tool puts before it, nor the `[cwd is
// now …]` behind it.
[[nodiscard]] std::string_view printed_by(std::string_view result);

// `command` as written, on one line: what a long text in it says after its first line is left out.
[[nodiscard]] std::string one_line(std::string_view command);

// `command` without what its `$(…)` hold: `make -j$(nproc) test` → `make -j test`.
[[nodiscard]] std::string without_runs(std::string_view command);

// `command` with each program outside the repository by its name alone: `cd a &&
// /opt/env/bin/python -m pytest` → `cd a && python -m pytest`. What a path in front of it sets is
// left out as well.
[[nodiscard]] std::string by_program(std::string_view command);

// The commands [first, last] for a reader: on one line, each cut at a screen's width.
[[nodiscard]] std::string
as_written(std::span<const Command> commands, std::size_t first, std::size_t last);
// The same with the command beside them that hides how they ended: `make test || true`.
[[nodiscard]] std::string
with_what_hides(std::span<const Command> commands, std::size_t first, std::size_t last);
// Of such a text only what hides `check`, the one it begins with: `|| true`. All of it when it
// begins with something else (`exit 0; make test`, the text of a script).
[[nodiscard]] std::string_view what_hides(std::string_view written, std::string_view check);

// Where `cd to` leads from `from`, empty for where it all began: `app`, `lib` → `app/lib`. What
// only the shell knows (`~/x`, `$DIR`) stays as written.
[[nodiscard]] std::string after_cd(std::string_view from, std::string_view to);

// The directory each of `commands` runs in, seen from the one the line begins in (empty); of a
// `cd`, where it leads. One in a `( … )` ends with it.
[[nodiscard]] std::vector<std::string> dirs_of(std::span<const Command> commands);

// How the commands of one line ended.
class LineExits {
public:
    // `exit`: the line's own exit code; `output`: what it printed, both streams.
    LineExits(std::span<const Command> commands, int exit, std::string_view output);

    // The exit code of command `i`. A code above 0 can be that of another command which `&&` joins
    // to it; unset when the line hides it (`x | tail`, `x || true`).
    [[nodiscard]] std::optional<int> of(std::size_t i) const;

    // The bash tool saw that the line never came to command `i`.
    [[nodiscard]] bool left_out(std::size_t i) const { return !codes_.empty() && codes_[i] < 0; }

    // The commands that `&&` and `|` join to `i`, `i` among them: [first, last).
    [[nodiscard]] std::pair<std::size_t, std::size_t> list_of(std::size_t i) const;

private:
    // Commands joined by `&&` and `|`: one exit code says how all of them ended.
    struct List {
        std::size_t first = 0;
        std::size_t last = 0;        // past the end
        std::optional<int> exit{};   // its own, as `$?` has it
        std::optional<int> before{}; // of what stands before its last pipe
        std::vector<int> pipe{};     // of the commands of its last pipe, from the first one on
        bool after_other = false;    // behind `||`: its first pipe may not have run
        std::size_t skipped = 0;     // up to here a 0 says nothing: `set -e; a && b; c` goes on
                                     // when `a` fails
        std::size_t printed = 0;     // the command that printed `exit`; 0: none did
    };

    [[nodiscard]] std::size_t pipe_first(std::size_t i) const;
    void split();
    // An `exit` or an `exec` in it can have ended the line, with the `code` it ended with, before
    // its last command, or a trap after it: `exit 0; make test`, `[ -f a ] || exit 1; make test`.
    [[nodiscard]] bool may_end_before_last(int code) const;
    // Fills doubts_.
    void doubt(std::span<const std::vector<std::string>> words);
    void tell(List& list, int code) const;
    void read_printed(int exit, std::string_view output);

    std::span<const Command> commands_;
    std::vector<int>
        codes_; // of each command, where the bash tool told them all; -1: it did not run
    std::vector<List> lists_;
    std::vector<bool> pipefail_; // by command: a `|` behind it hands its failure on
    // By command: where the block ends in which it may not have run, or may have failed unseen. A 0
    // from behind there says nothing of it.
    std::vector<std::size_t> doubts_;
};

} // namespace lol::app
