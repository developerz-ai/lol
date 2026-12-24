#pragma once

// How the guards read a command line: simple commands, their words and their redirections. Not a
// shell parser: enough to see what a command runs, and where it writes. Internal to src/lol/guards.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

using Words = std::vector<std::string>;

// A redirection of a simple command: `2>&1`, `>/dev/null`, `&>log`, `< in`, `<<EOF`, `<<<word`.
// Operators, never words: `git commit -m x 2>&1` is a commit and nothing else.
struct Redir {
    int fd = -1;          // the number before the operator; -1: its default, -2: `&>` (out and err)
    std::string op;       // > >> >| >& < <> <& << <<- <<<
    std::string target;   // the word after it (a here-document's delimiter)
    bool expands = false; // the shell expands something in the word, or in the here-document
    std::string body{};   // a here-document's lines, its delimiter line included
    bool literal = false; // a here-document with a quoted delimiter
};

// What stands between a command and the next one.
enum class Link : std::uint8_t { next, and_then, or_else, pipe, background };

struct Parsed {
    std::vector<Words> commands;
    std::vector<std::vector<bool>>
        expands; // per word: the shell expands something in (or after) it
    std::vector<std::vector<Redir>> redirects; // per command
    std::vector<Link> links;                   // per command: what joins it to the next one
    // Per command: the lines of every `"$(…)"` in its words, and of those in a here-document of its
    // own that the shell expands. They run before it, in a subshell. An unquoted `$(…)` stands
    // among the commands.
    std::vector<std::string> inside;
    std::string heredocs; // every here-document body, one after the other
    bool open = false;    // the last here-document has no end: whatever follows would be its text
    bool nested = false;  // a subshell or a substitution: a `cd` in it ends with it

    [[nodiscard]] bool pipes(std::size_t k) const { return links[k] == Link::pipe; }
};

// Splits a command line into simple commands (at ; & | && || newlines, $( ) and backticks), each
// a list of words with quotes removed and its redirections apart. Here-document bodies are data,
// never commands. `"$(cat <<'EOF' … EOF)"` is the text in it, as the shell reads it.
[[nodiscard]] Parsed parse_commands(std::string_view text);

[[nodiscard]] std::vector<Words> simple_commands(std::string_view text);

[[nodiscard]] std::string_view basename(std::string_view w);

// The here-document command `at` reads as its standard input: its own, or one that `cat` pipes into
// it. Null: another input, or none.
[[nodiscard]] const Redir* here_document(const Parsed& parsed, std::size_t at);

// What the commands before `at` may have put into the file that `at` calls `file`.
struct Written {
    std::string text{};  // every text it may hold by then
    bool unseen = false; // or one that only running the line tells
    bool sure = false;   // what it held before the line is gone
};

[[nodiscard]] Written written_before(const Parsed& parsed, std::size_t at, std::string_view file);

// Does the shell perhaps stand where it stood, behind the list that `cd` `at` is in? It may be
// skipped (`test -d x && cd x; rm y`), or a subshell of its own (`cd x | y`, `cd x && y & rm z`).
// A `cd` before it that is followed anyway does not count.
[[nodiscard]] bool cd_may_not_last(const Parsed& parsed, std::size_t at);

// And already for what `&&` joins to it: `x || cd y && z`, `x | cd y && z`.
[[nodiscard]] bool cd_may_be_left_out(const Parsed& parsed, std::size_t at);

// Where a `cd` goes, past its options (`cd -- x`, `cd -P x`); "~" for a bare one. nullopt: no `cd`,
// or one that the shell refuses.
[[nodiscard]] std::optional<std::string> cd_target(const Words& w);

// `to` seen from `from` as the `cd` `w` reads it: the shell drops `link/..`, with `-P` it goes
// through the link.
[[nodiscard]] std::filesystem::path
cd_path(const Words& w, const std::filesystem::path& from, const std::filesystem::path& to);

// The directory a `cd` run in `from` leads to; nullopt when only the shell knows it (`cd $X`,
// `cd -`).
[[nodiscard]] std::optional<std::filesystem::path> cd_to(const Words& w,
                                                         const std::filesystem::path& from);

// `~/x` under the home directory; any other word as it is.
[[nodiscard]] std::filesystem::path home_path(std::string_view word);

// The directory that `word` names for a program started in `from`. Nothing where only the shell can
// tell: a variable, a glob, another user's home, or `~` beside a directory of that very name (in
// quotes it means that one, and the words here have lost theirs).
[[nodiscard]] std::optional<std::filesystem::path> named_dir(std::string_view word,
                                                             const std::filesystem::path& from);

// `if`, `do`, `{`: what stands behind it may run or not.
[[nodiscard]] bool opens_block(const Words& w);

// Index of the word that is the command being run: past `if` and `do`, assignments, and `sudo -n`,
// `timeout 5` or `nice -n 5` with their options.
[[nodiscard]] std::size_t command_index(const Words& w);

// Index of the word that names the program which runs, wrappers like `env` and `sudo` included:
// past keywords and assignments.
[[nodiscard]] std::size_t program_index(const Words& w);

// The line that word `k` of command `at` has a shell run: `bash -lc '…'`, `sh <<'EOF'`, `eval …`.
// Empty: it is no such word, or nothing here says what runs (`bash x.sh`).
[[nodiscard]] std::string inner_line(const Parsed& parsed, std::size_t at, std::size_t k);

// `NAME=value`.
[[nodiscard]] bool is_assignment(std::string_view w);

// A word as the shell reads it back: bare when safe, else single-quoted.
[[nodiscard]] std::string shell_word(std::string_view w);

// `cd <dir>` with a directory known before it runs (no `-`, `~`, `$`, globs).
[[nodiscard]] bool literal_cd(const Words& w);

} // namespace lol::guards
