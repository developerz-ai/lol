#include "lol/app/command_line.hpp"

#include "lol/agent/history.hpp"
#include "lol/guards/shell.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/line_codes.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <set>
#include <utility>

namespace lol::app {

namespace {

constexpr std::size_t kWritten = 60; // of each command in as_written(), then `…`

// The delimiter of the here-document that `rest` opens (`<<EOF`, `<<-'EOF'`); empty for none.
std::string_view heredoc(std::string_view rest) {
    if (!rest.starts_with("<<") || rest.starts_with("<<<")) {
        return {};
    }
    rest.remove_prefix(rest.starts_with("<<-") ? 3 : 2);
    rest.remove_prefix(std::min(rest.find_first_not_of(" \t\\\"'"), rest.size()));
    return rest.substr(0, rest.find_first_of(" \t\n\\\"';&|<>()"));
}

// Where the here-document whose body starts at `at` ends: the newline after its last line. npos
// when nothing closes it, as it is none then: `$((a << b))`.
std::size_t heredoc_end(std::string_view line, std::size_t at, std::string_view delimiter) {
    while (at < line.size()) {
        const auto end = std::min(line.find('\n', at), line.size());
        auto row = line.substr(at, end - at);
        row.remove_prefix(std::min(row.find_first_not_of('\t'), row.size()));
        if (row == delimiter) {
            return end;
        }
        at = end + 1;
    }
    return std::string_view::npos;
}

// Drops what can stand before a command: blanks, `(`, and a line that goes on (`\` and a newline).
void skip_blank(std::string_view& command) {
    for (;;) {
        command.remove_prefix(std::min(command.find_first_not_of(" \t\n("), command.size()));
        if (!command.starts_with("\\\n")) {
            return;
        }
        command.remove_prefix(2);
    }
}

// `nest`: a `"$(…` is a shell of its own, part of its word. Off when its parentheses never close
// (`${x%(*}` opens one): the line is read again without it.
std::vector<Command> commands_of(std::string_view line, bool nest) {
    while (!line.empty() && std::string_view{" \t\n"}.contains(line.back())) {
        line.remove_suffix(1);
    }
    std::vector<Command> out;
    std::size_t begin = 0;
    std::size_t opens = 0; // since the last command
    std::size_t runs = 0;
    std::size_t closes = 0;
    const auto cut = [&](std::size_t end, Then then) {
        auto command = line.substr(begin, end - begin);
        skip_blank(command);
        if (!command.empty()) {
            out.push_back({.text = command,
                           .then = then,
                           .opens = std::exchange(opens, 0),
                           .runs = std::exchange(runs, 0),
                           .closes = std::exchange(closes, 0)});
        } else if (!out.empty() && out.back().then == Then::next) {
            out.back().then = then; // `a # why`, `a;`: what follows comes only now
        }
    };
    char quote = 0;
    // The open parentheses of each `"$(…` this is in: a shell of its own, part of that word.
    std::vector<int> nested;
    std::string_view document; // a here-document whose body starts on the next line
    std::set<std::string_view> unclosed;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        const char next = i + 1 < line.size() ? line[i + 1] : '\0';
        if (c == '\\' && quote != '\'') {
            ++i;
        } else if (nest && quote == '"' && c == '$' && next == '(') {
            nested.push_back(0);
            quote = 0;
            ++i;
        } else if (quote != 0) {
            quote = c == quote ? '\0' : quote;
        } else if (c == '$' && next == '\'') {
            i = guards::ansi_end(line, i);
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '#' && (i == 0 || std::string_view{" \t\n;&|("}.contains(line[i - 1]))) {
            // A comment: an apostrophe in it quotes nothing.
            const auto end = std::min(line.find('\n', i), line.size());
            if (nested.empty()) {
                cut(i, Then::next);
                begin = end;
            }
            i = end - 1;
        } else if (c == '<' && next == '<') {
            const auto opened = heredoc(line.substr(i));
            document = opened.empty() ? document : opened; // `<<<` is none, and ends none
            i += opened.empty() ? 2U : 1U;
        } else if (c == '\n' && !document.empty()) {
            const auto delimiter = std::exchange(document, {});
            // One that nothing closes is looked for once, however often it comes.
            const auto end = unclosed.contains(delimiter) ? std::string_view::npos
                                                          : heredoc_end(line, i + 1, delimiter);
            if (end == std::string_view::npos) {
                unclosed.insert(delimiter);
                --i; // no here-document: the newline counts as one
                continue;
            }
            if (nested.empty()) {
                cut(i, Then::next);
                begin = std::min(end + 1, line.size());
            }
            i = end;
        } else if (!nested.empty()) {
            if (c == '(') {
                ++nested.back();
            } else if (c == ')' && nested.back()-- == 0) {
                nested.pop_back();
                quote = '"';
            }
        } else if (c == '&' && (next == '>' || (i > 0 && line[i - 1] == '>'))) {
            continue; // `&>file`, `2>&1`
        } else if (std::string_view{";|&\n"}.contains(c)) {
            const bool twice = next == c && (c == '&' || c == '|');
            cut(i,
                c == '&'   ? (twice ? Then::if_ok : Then::background)
                : c == '|' ? (twice ? Then::if_failed : Then::pipe)
                           : Then::next);
            i += twice || (c == '|' && next == '&') ? 1U : 0U; // `|&` is a pipe too
            begin = i + 1;
        } else if (c == '(') {
            ++opens;
            runs += i > 0 && std::string_view{"$<>"}.contains(line[i - 1]) ? 1U : 0U;
        } else if (c == ')') {
            ++closes;
        }
    }
    if (!nested.empty()) {
        return commands_of(line, false);
    }
    cut(line.size(), Then::end);
    return out;
}

bool one_of(std::string_view word, std::initializer_list<std::string_view> any) {
    return std::ranges::contains(any, word);
}

// What each `( … )` a line is in has as its own, the line's first. A new one starts with a copy.
template <typename T>
void enter(std::vector<T>& shells, const Command& command) {
    const T own = shells.back();
    shells.resize(shells.size() + command.opens, own);
}

template <typename T>
void leave(std::vector<T>& shells, const Command& command) {
    // `case x in a)` opens none.
    shells.resize(shells.size() - std::min(command.closes, shells.size() - 1));
}

std::vector<std::string_view> rows_of(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const auto end = std::min(text.find('\n'), text.size());
        out.push_back(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return out;
}

// What the bash tool says of a pipe that hides a check's exit code (15 § 3): the last one in
// `output`, as a program can print such a row too. Behind output without a last newline it stands
// on that output's row.
std::vector<int> pipe_codes(std::string_view output) {
    constexpr std::string_view kSaid = "[exit codes of the pipe: ";
    const auto at = output.rfind(kSaid);
    if (at == output.npos) {
        return {};
    }
    output.remove_prefix(at + kSaid.size());
    const auto end = output.find_first_of("]\n");
    if (end == output.npos || output[end] != ']') {
        return {};
    }
    std::vector<int> out;
    for (const auto& word : words_of(output.substr(0, end))) {
        out.push_back(number(word).value_or(-1));
    }
    return out;
}

std::string_view between(Then then) {
    switch (then) {
    case Then::if_ok:
        return " && ";
    case Then::if_failed:
        return " || ";
    case Then::pipe:
        return " | ";
    case Then::background:
        return " & ";
    default:
        return "; ";
    }
}

// The codes of a row are of a line that ended with `exit`: one of its last pipe's, as `pipefail`
// hands on any of them. Only red or green: an error of the shell's own (`set -u`) ends the line
// with another code than its command has.
bool end_with(std::span<const int> codes, int exit) {
    return std::ranges::any_of(codes, [exit](int code) { return (code == 0) == (exit == 0); });
}

// The codes of the bash tool's row about a whole line, `[exit codes: npm 1 | tail 0; git -]`, one
// for each of `commands`, -1 for one that did not run. Empty: no such row, or one that a program
// printed, of another line: with other names, or that does not end as this one did, with `exit`.
std::vector<int> line_codes(std::span<const Command> commands, int exit, std::string_view output) {
    constexpr std::string_view kSaid = "[exit codes: ";
    const auto at = output.rfind(kSaid);
    if (at == output.npos) {
        return {};
    }
    output.remove_prefix(at + kSaid.size());
    std::vector<int> out;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto name = output.find_first_of(" \n");
        const auto command = guards::simple_commands(commands[i].text); // read as the tool does
        if (name == output.npos || output[name] != ' ' || command.empty() ||
            output.substr(0, name) != tools::name_of(command.front())) {
            return {};
        }
        output.remove_prefix(name + 1);
        const auto end = std::min(output.find_first_of(" ;]\n"), output.size());
        const auto code = output.substr(0, end);
        out.push_back(code == "-" ? -1 : number(code).value_or(-2));
        output.remove_prefix(end);
        const auto behind = i + 1 < commands.size() ? between(commands[i].then) : "]";
        if (out.back() == -2 || !output.starts_with(behind)) {
            return {};
        }
        output.remove_prefix(behind.size());
    }
    auto from = out.size() - 1;
    while (from > 0 && commands[from - 1].then == Then::pipe) {
        --from;
    }
    return out.back() < 0 || end_with(std::span(out).subspan(from), exit) ? out
                                                                          : std::vector<int>{};
}

constexpr std::string_view kStatus = "$?";
constexpr std::string_view kPiped = "${PIPESTATUS[0]}";

// An `echo` that prints an exit code: the text around it.
struct Echo {
    std::string before;
    std::string after;

    bool operator==(const Echo&) const = default;
};

// `echo "exit: $?"`, where `code` is how the line writes the exit code.
std::optional<Echo> echo_of(std::span<const std::string> words, std::string_view code) {
    if (words.empty() || words.front() != "echo") {
        return std::nullopt;
    }
    std::string text;
    for (const auto& word : words.subspan(1)) {
        if (word == ">&2" || word == "1>&2" || (text.empty() && word == "-e")) {
            continue;
        }
        if (word.contains('>')) {
            return std::nullopt; // it goes to a file
        }
        text += (text.empty() ? "" : " ") + word;
    }
    const auto at = text.find(code);
    if (at == std::string::npos) {
        return std::nullopt;
    }
    Echo out{.before = text.substr(0, at), .after = text.substr(at + code.size())};
    // Anything else the shell fills in, or a longer name, is a text not known here.
    const bool plain = out.before.find_first_of("$`") == std::string::npos &&
                       out.after.find_first_of("$`") == std::string::npos;
    const bool whole =
        !code.starts_with('$') || code == kStatus || code.ends_with('}') || out.after.empty() ||
        (std::isalnum(static_cast<unsigned char>(out.after[0])) == 0 && out.after[0] != '_');
    return plain && whole ? std::optional{std::move(out)} : std::nullopt;
}

std::optional<int> printed(const Echo& echo, std::string_view row) {
    if (row.size() <= echo.before.size() + echo.after.size() || !row.starts_with(echo.before) ||
        !row.ends_with(echo.after)) {
        return std::nullopt;
    }
    return number(
        row.substr(echo.before.size(), row.size() - echo.before.size() - echo.after.size()));
}

} // namespace

std::vector<Command> commands_of(std::string_view line) {
    return commands_of(line, true);
}

Words words_of(std::string_view command) {
    Words out;
    std::string word;
    bool open = false;
    char quote = 0;
    for (std::size_t i = 0; i < command.size(); ++i) {
        const char c = command[i];
        if (c == '\\' && quote != '\'' && i + 1 < command.size()) {
            if (command[++i] != '\n') { // else the line goes on
                word += command[i];
                open = true;
            }
        } else if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else {
                word += c;
            }
        } else if (c == '$' && command.substr(i).starts_with("$'")) {
            i = guards::ansi_end(command, i, &word);
            open = true;
        } else if (c == '"' || c == '\'') {
            quote = c;
            open = true;
        } else if (std::string_view{" \t\r\n()"}.contains(c)) {
            if (open) {
                out.push_back(std::exchange(word, {}));
            }
            open = false;
        } else {
            word += c;
            open = true;
        }
    }
    if (open) {
        out.push_back(std::move(word));
    }
    return out;
}

std::span<const std::string> program_of(std::span<const std::string> words) {
    // What runs another command, with the letters of its options that take a value: the words after
    // them are that command.
    struct Runner {
        std::string_view name;
        std::string_view with_value;
    };

    static constexpr std::array<Runner, 17> kRunners{{{"sudo", "ugpCh"},
                                                      {"env", "uC"},
                                                      {"command", ""},
                                                      {"exec", "a"},
                                                      {"nohup", ""},
                                                      {"nice", "n"},
                                                      {"time", "fo"},
                                                      {"timeout", "ks"},
                                                      {"xargs", "InPLsdEa"},
                                                      {"heavy", ""},
                                                      {"then", ""},
                                                      {"do", ""},
                                                      {"else", ""},
                                                      {"if", ""},
                                                      {"while", ""},
                                                      {"!", ""},
                                                      {"{", ""}}};
    const Runner* runner = nullptr;
    while (!words.empty()) {
        const std::string_view word = words.front();
        std::size_t skip = 1;
        if (word == "command" && words.size() > 1 && one_of(words[1], {"-v", "-V"})) {
            break; // it asks for a program and runs none
        }
        if (const auto found = std::ranges::find(kRunners, word, &Runner::name);
            found != kRunners.end()) {
            runner = &*found;
        } else if (runner != nullptr && word.starts_with('-')) {
            skip = word.size() == 2 && runner->with_value.contains(word[1]) ? 2 : 1;
        } else if (!(word.contains('=') &&
                     !word.starts_with('-')) && // `A=1 rm`
                                                // The value of a long option (`--max-procs 4`) or a
                                                // duration (`timeout 5m`).
                   !(runner != nullptr &&
                     word.find_first_of("0123456789") == (word.starts_with('.') ? 1U : 0U) &&
                     word.find_first_not_of("0123456789.smhd") == word.npos)) {
            break;
        }
        words = words.subspan(std::min(skip, words.size()));
    }
    return words;
}

std::span<const std::string> told(std::span<const std::string> words, std::string_view program) {
    words = program_of(words);
    if (words.empty() || std::string_view{words[0]}.substr(words[0].rfind('/') + 1) != program) {
        return {};
    }
    words = words.subspan(1);
    while (!words.empty() && words.front().starts_with('-')) {
        const std::string_view option = words.front();
        const bool takes_value =
            option == "-C" || option == "-c" || option == "-R" || option == "--repo";
        words = words.subspan(std::min<std::size_t>(takes_value ? 2 : 1, words.size()));
    }
    return words;
}

bool starts(std::span<const std::string> words, std::initializer_list<std::string_view> with) {
    return words.size() >= with.size() &&
           std::ranges::equal(words.first(with.size()), with, std::equal_to<std::string_view>{});
}

std::optional<int> number(std::string_view text) {
    int n = 0;
    const auto [at, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    return ec == std::errc{} && at == text.data() + text.size() && !text.empty() ? std::optional{n}
                                                                                 : std::nullopt;
}

std::string_view printed_by(std::string_view result) {
    const auto row = result.find('\n');
    auto printed = row == result.npos ? std::string_view{} : result.substr(row + 1);
    const auto last = printed.rfind('\n') + 1; // npos + 1 is 0
    if (printed.substr(last).starts_with("[cwd is ") && printed.ends_with(']')) {
        printed = printed.substr(0, std::max<std::size_t>(last, 1) - 1);
    }
    return printed;
}

std::string by_program(std::string_view command) {
    std::string out;
    std::size_t done = 0; // of `command`, in `out`
    const auto drop = [&](std::size_t from, std::size_t to) {
        out += command.substr(done, from - done);
        done = to;
    };
    for (const auto& c : commands_of(command)) {
        auto at = static_cast<std::size_t>(c.text.data() - command.data());
        const auto end = at + c.text.size();
        const auto words = words_of(c.text);
        const auto own = words.size() - program_of(words).size();
        for (std::size_t k = 0; k <= own && k < words.size(); ++k) {
            const auto& word = words[k];
            at = command.find(word, at);
            if (at >= end) {
                break; // quoted
            }
            const auto behind = command.find_first_not_of(' ', at + word.size());
            if (k == own && std::string_view{"/~$"}.contains(word[0])) {
                drop(at, at + word.rfind('/') + 1); // npos + 1 is 0
            } else if (k < own && word.contains('=') && word.contains('/') && behind < end) {
                drop(at, behind);
            }
            at += word.size();
        }
    }
    return out + std::string{command.substr(done)};
}

std::string as_written(std::span<const Command> commands, std::size_t first, std::size_t last) {
    std::string out;
    for (auto i = first; i <= last; ++i) {
        auto text = by_program(one_line(commands[i].text));
        // one_line() leaves the end of `url=$(gh pr create)` out, as it does that of `(cd a; b)`.
        const auto open = std::ranges::count(text, '(') - std::ranges::count(text, ')');
        if (text.size() > kWritten) {
            text = std::string{agent::first_line(text, kWritten)} + "…";
        } else if (open > 0 && text.contains("$(")) {
            text += ')';
        }
        out += text;
        out += i < last ? between(commands[i].then) : "";
    }
    return out;
}

std::string without_runs(std::string_view command) {
    std::string out;
    while (true) {
        const auto at = command.find("$(");
        out += command.substr(0, at);
        if (at == command.npos) {
            return out;
        }
        int open = 0;
        auto end = at + 1;
        for (; end < command.size(); ++end) {
            open += command[end] == '(' ? 1 : command[end] == ')' ? -1 : 0;
            if (open == 0) {
                break;
            }
        }
        command.remove_prefix(std::min(end + 1, command.size()));
    }
}

std::string
with_what_hides(std::span<const Command> commands, std::size_t first, std::size_t last) {
    if (last + 1 < commands.size()) {
        ++last;
    } else if (first > 0) { // the line may have been over before it: `exit 0; make test`
        --first;
    }
    return as_written(commands, first, last);
}

std::string_view what_hides(std::string_view written, std::string_view check) {
    constexpr std::string_view kCut = "…";
    if (const auto place = check.find(" && "); check.starts_with("cd ") && place != check.npos) {
        check.remove_prefix(place + 4);
    }
    // A cut leaves out up to three bytes more, so as not to split a character.
    if (check.empty() || !written.starts_with(check.substr(0, kWritten - 3))) {
        return written;
    }
    // A quote that is open where the check was cut is closed by nothing: read on from there.
    const auto cut =
        written.rfind(kCut, written.size() - std::min(written.size(), kCut.size() + 1));
    const auto rest = written.substr(cut == written.npos ? 0 : cut);
    const auto commands = commands_of(rest);
    if (commands.size() < 2) {
        return written;
    }
    const auto before = commands[commands.size() - 2].text;
    auto out = rest.substr(static_cast<std::size_t>(before.data() - rest.data()) + before.size());
    out.remove_prefix(std::min(out.find_first_not_of(' '), out.size()));
    return out;
}

std::string one_line(std::string_view command) {
    command = command.substr(0, command.find_last_not_of(" \t\n)") + 1);
    std::string out;
    for (std::size_t at = 0; at < command.size();) {
        const auto end = std::min(command.find('\n', at), command.size());
        const auto row = command.substr(at, end - at);
        if (end == command.size() || !row.ends_with('\\')) {
            out += row;
            return out + (end == command.size() ? "" : " …");
        }
        out += row.substr(0, row.size() - 1); // it goes on
        while (out.ends_with(' ')) {
            out.pop_back();
        }
        out += ' ';
        at = std::min(command.find_first_not_of(" \t", end + 1), command.size());
    }
    return out;
}

std::string after_cd(std::string_view from, std::string_view to) {
    constexpr std::string_view kShellKnows = "~$`-";
    if (to.find_first_of(kShellKnows) == 0) {
        return std::string{to};
    }
    const auto path = std::filesystem::path{from} / to;
    if (from.find_first_of(kShellKnows) == 0 && path.is_relative()) {
        return path.generic_string(); // `$DIR/..` is not where it began
    }
    auto out = path.lexically_normal().generic_string();
    if (out.size() > 1 && out.ends_with('/')) {
        out.pop_back();
    }
    return out == "." ? std::string{} : out;
}

std::vector<std::string> dirs_of(std::span<const Command> commands) {
    std::vector<std::string> out;
    out.reserve(commands.size());
    std::vector<std::string> shells(1);
    for (const auto& command : commands) {
        enter(shells, command);
        const auto all = words_of(command.text);
        if (const auto words = program_of(all); !words.empty() && words.front() == "cd") {
            shells.back() = after_cd(shells.back(), words.size() > 1 ? words[1] : "~");
        }
        out.push_back(shells.back());
        leave(shells, command);
    }
    return out;
}

std::size_t LineExits::pipe_first(std::size_t i) const {
    while (i > 0 && commands_[i - 1].then == Then::pipe) {
        --i;
    }
    return i;
}

LineExits::LineExits(std::span<const Command> commands, int exit, std::string_view output)
    : commands_(commands) {
    split();
    codes_ = commands.empty() ? std::vector<int>{} : line_codes(commands, exit, output);
    if (lists_.empty() || !codes_.empty()) {
        return;
    }
    if (auto& last = lists_.back();
        commands_.back().then == Then::end && !may_end_before_last(exit)) {
        tell(last, exit);
        const auto from = pipe_first(last.last - 1);
        if (auto codes = pipe_codes(output);
            codes.size() == last.last - from && codes.size() > 1 && end_with(codes, exit)) {
            last.pipe = std::move(codes);
            last.before = 0; // the pipe ran
        }
    }
    read_printed(exit, output);
}

bool LineExits::may_end_before_last(int code) const {
    static constexpr std::array<std::string_view, 4> kBefore{"then", "do", "else", "{"};
    return std::ranges::any_of(commands_.first(commands_.size() - 1), [code](const Command& c) {
        const auto all = words_of(c.text);
        std::span<const std::string> words = all;
        while (!words.empty() && std::ranges::contains(kBefore, words.front())) {
            words = words.subspan(1);
        }
        if (words.empty()) {
            return false;
        }
        const auto after = words.subspan(1);
        if (words.front() == "trap") { // has the last word; `exit $code` is taken at its own
            return std::ranges::contains(after, "EXIT") &&
                   after.front().contains(std::format("exit {}", code));
        }
        if (words.front() == "exit") { // with another code written, the line would have ended so
            return after.empty() || number(after.front()).value_or(code) == code;
        }
        // `exec make` runs in the shell's place; `exec 2>&1` only turns its output.
        return words.front() == "exec" && !after.empty() &&
               after.front().find_first_of("<>") == std::string::npos;
    });
}

// `list` ended with `code`, as `$?` has it.
void LineExits::tell(List& list, int code) const {
    list.exit = code;
    // A code above 0 behind a pipe may be the pipe's last command's: `a && b | grep x`.
    const bool piped = pipe_first(list.last - 1) != list.last - 1;
    list.before = !piped || code == 0 ? std::optional{code} : std::nullopt;
}

void LineExits::doubt(std::span<const Words> words) {
    enum class Is : std::uint8_t {
        shell,  // `( … )`
        runs,   // `x=$( … )`: the command ends as it does
        inside, // `echo $( … )`, whose end is lost
        group,  // `{ …; }`
        loop,   // `for d in a b`
        maybe,  // nobody knows whether it runs, or its end is lost: an `if`, a function
    };

    struct Block {
        Is is = Is::maybe;
        std::size_t first = 0;
        bool shell = false; // it ends with a `)`
    };

    constexpr auto kNone = std::string::npos;
    doubts_.assign(commands_.size(), kNone);
    std::vector<Block> open;
    // The innermost `( … )`, or other block, ends at command `at`.
    const auto close = [&](bool shell, std::size_t at, Then behind) {
        const auto its = std::ranges::find_last_if(open, [shell](const Block& b) {
                             return shell == b.shell;
                         }).begin();
        if (its == open.end()) {
            return; // the `)` of `case x in a)`
        }
        const auto is = its->is;
        const auto first = its->first;
        open.erase(its);
        const auto before = first > 0 ? commands_[first - 1].then : Then::next;
        const bool goes_on = behind == Then::next || behind == Then::background;
        const bool piped = behind == Then::pipe && !pipefail_[at];
        auto from = first; // up to where a 0 from behind it says nothing
        if (is == Is::maybe || is == Is::inside || before == Then::if_failed ||
            (before == Then::if_ok && goes_on) || (!shell && piped) ||
            (is == Is::loop && behind == Then::if_ok)) {
            from = at + 1;
        } else if (is == Is::runs || piped || behind == Then::if_ok) {
            // `set -e` stops nothing in there: its end is that of its last list.
            for (auto i = first; i + (shell ? 0 : 1) < at; ++i) {
                const auto then = commands_[i].then;
                from = then == Then::if_ok || then == Then::pipe ? from : i + 1;
            }
        }
        for (auto i = first; i < from; ++i) {
            doubts_[i] = std::min(doubts_[i], at);
        }
    };
    const bool leaves = std::ranges::any_of(words, [](const Words& w) {
        const auto program = program_of(w);
        return starts(program, {"break"}) || starts(program, {"continue"}) ||
               std::ranges::contains(w, "nullglob");
    });
    for (std::size_t i = 0; i < commands_.size(); ++i) {
        const auto& [text, then, opens, runs, closes] = commands_[i];
        const auto& w = words[i];
        const auto named = text.find("()");
        const bool defined = named != text.npos && words_of(text.substr(0, named)).size() == 1;
        bool function = defined; // `name() {`
        bool turned = false;     // `! { …; }`
        for (std::size_t k = function ? 1 : 0; k < w.size(); ++k) {
            const std::string_view word = w[k];
            if (word == "function") {
                function = true;
                ++k; // its name
            } else if (word == "!") {
                turned = true;
            } else if (word == "{") {
                open.push_back({.is = function || turned ? Is::maybe : Is::group, .first = i});
                function = turned = false;
            } else if (one_of(word, {"if", "while", "until", "case", "select"})) {
                open.push_back({.is = Is::maybe, .first = i});
            } else if (word == "for") {
                // One over words that stand there runs for each of them.
                const bool sure = !leaves && w.size() > k + 3 && w[k + 2] == "in" &&
                                  text.find_first_of("$`") == text.npos;
                open.push_back({.is = sure ? Is::loop : Is::maybe, .first = i});
            } else if (one_of(word, {"fi", "done", "esac", "}"})) {
                close(false, i, then);
            } else if (!one_of(word, {"then", "do", "else", "elif", "time"})) {
                break;
            }
        }
        for (std::size_t n = defined ? 1 : 0; n < opens; ++n) {
            if (n + runs < opens) {
                open.push_back(
                    {.is = function || turned ? Is::maybe : Is::shell, .first = i, .shell = true});
                continue;
            }
            // `x=$(make test)` ends as the check does, `echo $(make test)` does not. Nor does `make
            // -j$(nproc)` as `nproc`, but then it is the check.
            const auto outer = without_runs(text);
            const auto all = words_of(outer);
            const bool assigns = program_of(all).empty();
            const bool checks = tools::is_heavy(outer, {});
            open.push_back({.is = assigns ? Is::runs : Is::inside,
                            .first = checks ? i + 1 : i,
                            .shell = true});
        }
        for (std::size_t n = defined ? 2 : 1; n <= closes; ++n) {
            close(true, i, n == closes ? then : Then::end);
        }
    }
}

void LineExits::split() {
    std::vector<Words> words;
    words.reserve(commands_.size());
    for (const auto& c : commands_) {
        words.push_back(words_of(c.text));
    }
    const auto starts_with_any = [&](std::initializer_list<std::string_view> any) {
        return std::ranges::any_of(
            words, [&](const Words& w) { return !w.empty() && std::ranges::contains(any, w[0]); });
    };
    // `set -e` stops at no command of a condition, nor in a branch that is not taken. Of such a
    // block further in the line, doubt() knows.
    const bool straight = !starts_with_any({"if", "while", "until", "case"});

    struct Options {
        bool errexit = false;
        bool pipefail = false;
    };

    std::vector<Options> shells(1);
    bool chain = false; // an `&&` since the last `;`
    bool steps = false; // `( a; b )` under `set -e` in this list
    List list;
    for (std::size_t i = 0; i < commands_.size(); ++i) {
        enter(shells, commands_[i]);
        const bool sets = !words[i].empty() && words[i][0] == "set";
        for (const auto& w : sets ? words[i] : Words{}) {
            const bool on = w.starts_with('-');
            if ((on || w.starts_with('+')) && w.contains('e')) {
                shells.back().errexit = on;
            }
            if (w == "pipefail") {
                shells.back().pipefail = std::ranges::none_of(
                    words[i], [](const auto& o) { return o.starts_with('+'); });
            }
        }
        leave(shells, commands_[i]); // what stands behind it is read by the shell around
        const auto [errexit, pipefail] = shells.back();
        pipefail_.push_back(pipefail);
        const auto then = commands_[i].then;
        const bool joined = then == Then::if_ok || then == Then::pipe ||
                            (then == Then::next && errexit && straight);
        chain = chain || then == Then::if_ok;
        if (joined && !sets) {
            if (then == Then::next) {
                steps = steps || shells.size() > 1;
                list.skipped = std::exchange(chain, false) ? i + 1 : list.skipped;
            } else if (then == Then::if_ok ? steps : commands_[i].closes > 0 && !pipefail) {
                list.skipped = i; // `(a; b) && c` goes on when `a` fails, `(a && b) | c` too
            }
            continue;
        }
        chain = false;
        steps = false;
        list.last = i + 1;
        lists_.push_back(list);
        list = {.first = i + 1, .after_other = then == Then::if_failed};
    }
    if (list.first < commands_.size()) { // it ends in an `&&` or a pipe that leads nowhere
        list.last = commands_.size();
        lists_.push_back(list);
    }
    doubt(words);
}

// `x; echo "exit $?"` and `x; rc=$?; …; echo "rc=$rc"`: the line prints the code of its list `x`.
void LineExits::read_printed(int exit, std::string_view output) {
    struct Asked {
        List* list;
        Echo echo;
        bool piped; // `${PIPESTATUS[0]}`: of the first command of its pipe
        bool ends_line;
        std::size_t reader; // the command that has the code
    };

    std::vector<Asked> asked;
    const auto learn = [this](const Asked& a, int code) {
        a.list->printed = a.reader;
        if (!a.piped) {
            tell(*a.list, code);
            return;
        }
        a.list->pipe.assign(1, code); // GCC 14 warns of `= {code}`, wrongly
        a.list->before = code == 0 ? std::optional{0} : std::nullopt;
    };
    for (std::size_t k = 0; k + 1 < lists_.size(); ++k) {
        auto& list = lists_[k];
        if (commands_[list.last - 1].then != Then::next) {
            continue;
        }
        const auto reader = lists_[k + 1].first;
        const auto words = words_of(commands_[reader].text);
        for (const auto code : {kStatus, kPiped}) {
            Asked a{.list = &list,
                    .echo = {},
                    .piped = code == kPiped,
                    .ends_line = reader + 1 == commands_.size(),
                    .reader = reader};
            if (auto echo = echo_of(words, code)) {
                a.echo = std::move(*echo);
                asked.push_back(std::move(a));
                continue;
            }
            const auto equals = words.size() == 1 ? words[0].find('=') : std::string::npos;
            if (equals == std::string::npos ||
                std::string_view{words[0]}.substr(equals + 1) != code) {
                continue;
            }
            const auto name = words[0].substr(0, equals);
            for (auto i = reader + 1; i < commands_.size(); ++i) {
                const auto later = words_of(commands_[i].text);
                if (!later.empty() && later[0].starts_with(name + "=")) {
                    break; // from here on it holds something else
                }
                const std::array<std::string, 2> spelled{"${" + name + "}", "$" + name};
                a.ends_line = i + 1 == commands_.size();
                if (a.ends_line && later.size() == 2 && later[0] == "exit" &&
                    std::ranges::contains(spelled, later[1])) {
                    if (exit != 0 || !may_end_before_last(exit)) { // `[ -f x ] || exit 0; …`
                        learn(a, exit);
                    }
                    break;
                }
                auto echo = echo_of(later, spelled[0]);
                if (echo = echo ? echo : echo_of(later, spelled[1]); echo) {
                    a.echo = std::move(*echo);
                    asked.push_back(a);
                    break;
                }
            }
        }
    }
    const auto rows = rows_of(output);
    for (const auto& a : asked) {
        if (a.echo == Echo{}) { // a bare number: only the last row is known to be this one
            if (const auto code = rows.empty() ? std::nullopt : number(rows.back());
                code && a.ends_line) {
                learn(a, *code);
            }
            continue;
        }
        // The k-th of several alike printed the k-th row of that shape; a row too many or too few,
        // and which is whose is not known.
        const auto alike = [&a](const Asked& other) { return other.echo == a.echo; };
        std::vector<int> codes;
        for (const auto row : rows) {
            if (const auto code = printed(a.echo, row)) {
                codes.push_back(*code);
            }
        }
        if (std::cmp_equal(codes.size(), std::ranges::count_if(asked, alike))) {
            learn(a,
                  codes[static_cast<std::size_t>(
                      std::count_if(std::as_const(asked).data(), &a, alike))]);
        }
    }
}

std::pair<std::size_t, std::size_t> LineExits::list_of(std::size_t i) const {
    const auto list =
        std::ranges::find_if(lists_, [i](const List& l) { return i >= l.first && i < l.last; });
    return {list->first, list->last};
}

std::optional<int> LineExits::of(std::size_t i) const {
    if (!codes_.empty()) {
        return codes_[i] < 0 ? std::nullopt : std::optional{codes_[i]};
    }
    const auto list =
        std::ranges::find_if(lists_, [i](const List& l) { return i >= l.first && i < l.last; });
    if (list == lists_.end()) {
        return std::nullopt;
    }
    // Its code decides a condition, or is turned around: the line's own says nothing of it.
    for (const auto& word : words_of(commands_[i].text)) {
        if (one_of(word, {"!", "if", "elif", "while", "until"})) {
            return std::nullopt;
        }
        if (!one_of(word, {"do", "then", "else", "{", "time"})) {
            break;
        }
    }
    const auto last_pipe = pipe_first(list->last - 1);
    const bool piped = commands_[i].then == Then::pipe;
    auto end = i; // of its pipe, as far as each `|` hands its failure on
    while (end + 1 < list->last && commands_[end].then == Then::pipe && pipefail_[end]) {
        ++end;
    }
    const bool told = commands_[end].then != Then::pipe;
    // With `pipefail`, a code above 0 is that of any command of the pipe.
    const bool shared = piped || (i > last_pipe && pipefail_[i - 1]);
    std::optional<int> code;
    if (i >= last_pipe && i - last_pipe < list->pipe.size()) {
        code = list->pipe[i - last_pipe];
    } else if (told && i < last_pipe) {
        code = list->before;
    } else if (told && (list->exit == 0 || !shared)) {
        code = list->exit;
    }
    // What printed the code ran in the same block, or the block may have been left out.
    const bool doubted =
        doubts_[i] != std::string::npos && (list->printed == 0 || list->printed > doubts_[i]);
    const bool may_not_have_run =
        doubted || i < list->skipped || (list->after_other && pipe_first(i) == list->first);
    return may_not_have_run && code == 0 ? std::nullopt : code;
}

} // namespace lol::app
