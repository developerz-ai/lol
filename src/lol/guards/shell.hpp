#pragma once

// How the guards read a command line: simple commands, their words and their redirections. Not a
// shell parser: enough to see what a command runs, and where it writes. Internal to src/lol/guards.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

// Where `$'…'` at text[i] ends, on its last quote; the end of `text` when there is none. `said`
// gets what it stands for, but a character by its Unicode number (`\u00e9`) as it is written.
[[nodiscard]] std::size_t
ansi_end(std::string_view text, std::size_t i, std::string* said = nullptr);

// What stands between a command and the next one.
enum class Link : std::uint8_t { next, and_then, or_else, pipe, background };

struct Parsed {
    std::vector<Words> commands;
    std::vector<std::vector<bool>>
        expands; // per word: the shell expands something in (or after) it
    // Per command: words of it come from another one: `rm $(…)`, `rm a-$(…)`, and `rm !(a)`.
    std::vector<bool> cut;
    std::vector<std::vector<Redir>> redirects; // per command
    std::vector<Link> links;                   // per command: what joins it to the next one
    // Per command: the lines of every `"$(…)"` in its words, and of those in a here-document of its
    // own that the shell expands. They run before it, in a subshell. An unquoted `$(…)` stands
    // among the commands.
    std::vector<std::string> inside;
    // Per command: the brackets right before it, those of a `$(` and of a `case`'s label as well.
    std::vector<std::string> brackets;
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

// Is `word`, where a command starts, one that opens a block, parts it (`else`) or closes it?
enum class Block : std::uint8_t { none, opens, parts, closes };

[[nodiscard]] Block block_word(std::string_view word);

// Of the places a line may stand in each once, and no more than anyone can follow: the newest.
// False: there were more. Every `cd` that may not run would double them.
inline constexpr std::size_t kMostPlaces = 128;

template <class Place>
[[nodiscard]] bool keep_few(std::vector<Place>& places, std::size_t most = kMostPlaces) {
    std::vector<Place> few;
    bool all = true;
    for (auto at = places.rbegin(); at != places.rend() && all; ++at) {
        if (!std::ranges::contains(few, *at)) {
            all = few.size() < most;
            if (all) {
                few.push_back(std::move(*at));
            }
        }
    }
    std::ranges::reverse(few);
    places = std::move(few);
    return all;
}

// What reading one line may cost, each command in each place it may run in, in every shell and
// substitution. A line that people or models write takes some hundred of 20,000.
class Looks {
public:
    static constexpr std::size_t kMost = 20'000;

    // False from the look on that is one too many.
    bool take(std::size_t looks) {
        taken_ = looks < kMost - taken_ ? taken_ + looks : kMost;
        return taken_ < kMost;
    }

    [[nodiscard]] std::size_t taken() const { return taken_; }

private:
    std::size_t taken_ = 0;
};

// Where the commands of a line may run, as its brackets and blocks say. A subshell's `cd` ends with
// it. What is in an `if`, a loop, a function or a `{ … } | x` may not run, or not here: behind it
// the shell stands where one of its `cd`s led, or where it stood before.
template <class Place>
class Blocks {
public:
    // Before command `at` is looked at, with the places the one before it left. `failed`: where the
    // shell stands had a `cd` before it failed. A subshell starts in none of them, but behind it
    // they count: whether `&&` or `;` stands there is not known here.
    void enter(const Parsed& parsed,
               std::size_t at,
               std::vector<Place>& places,
               const std::vector<Place>& failed = {}) {
        // `name() {`, `name() (`, and what stands in one.
        bool function = in_function() || parsed.brackets[at].contains("()");
        for (const char bracket : parsed.brackets[at]) {
            if (bracket == '(') {
                open_.push_back({.subshell = true, .function = function, .before = places});
                auto& before = open_.back().before;
                before.insert(before.end(), failed.begin(), failed.end());
            } else if (!open_.empty() && open_.back().subshell) {
                places = std::move(open_.back().before);
                open_.pop_back();
                function = in_function() || parsed.brackets[at].contains("()");
            } else { // a label of a `case`
                skipped(places);
            }
        }
        const auto& words = parsed.commands[at];
        for (std::size_t k = 0; k < words.size(); ++k) {
            const auto is = block_word(words[k]);
            if (is == Block::opens) {
                open_.push_back({.function = function, .before = places});
            } else if (is != Block::none) {
                skipped(places);
                if (is == Block::closes && !open_.empty() && !open_.back().subshell) {
                    open_.pop_back();
                }
            } else if (words[k] == "function") {
                function = true;
                ++k; // its name
            } else if (!std::ranges::contains(kBefore, words[k])) {
                break; // the command itself
            }
        }
    }

    // In a function's body, which runs where it is called from.
    [[nodiscard]] bool in_function() const { return !open_.empty() && open_.back().function; }

private:
    static constexpr std::array<std::string_view, 5> kBefore{"then", "do", "!", "time", "coproc"};

    // What stands in the innermost block may not have run.
    void skipped(std::vector<Place>& places) const {
        if (open_.empty() || open_.back().subshell) {
            return;
        }
        for (const auto& place : open_.back().before) {
            if (!std::ranges::contains(places, place)) {
                places.push_back(place);
            }
        }
    }

    struct Open {
        bool subshell = false;
        bool function = false;
        std::vector<Place> before;
    };

    std::vector<Open> open_;
};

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
// `NAME+=value`, which stands before a command as well: `PATH+=:bin git push`.
[[nodiscard]] bool is_appending(std::string_view w);

// A word as the shell reads it back: bare when safe, else single-quoted.
[[nodiscard]] std::string shell_word(std::string_view w);

// `cd <dir>` with a directory known before it runs (no `-`, `~`, `$`, globs).
[[nodiscard]] bool literal_cd(const Words& w);

} // namespace lol::guards
