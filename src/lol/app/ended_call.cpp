#include "lol/app/ended_call.hpp"

#include "lol/agent/judge.hpp"
#include "lol/app/command_line.hpp"
#include "lol/app/tool_facts.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <span>

namespace lol::app {

namespace {

// What a model puts beside the command it is after, over in no time.
bool quick(std::string_view program) {
    static constexpr std::array<std::string_view, 19> kQuick{"cd",
                                                             "set",
                                                             "export",
                                                             "exit",
                                                             "true",
                                                             "echo",
                                                             "printf",
                                                             "cat",
                                                             "head",
                                                             "tail",
                                                             "grep",
                                                             "wc",
                                                             "sort",
                                                             "diff",
                                                             "cmp",
                                                             "date",
                                                             "sha256sum",
                                                             "md5sum",
                                                             "["};
    return std::ranges::contains(kQuick, program);
}

// `command` on one line, without its redirects.
std::string bare(std::string_view command) {
    return without_redirects(one_line(command));
}

// `command` from the program it runs on, its assignments kept: `N=9 time python3 a.py` → `N=9
// python3 a.py`.
std::string without_runners(std::string_view command, std::span<const std::string> words) {
    const auto before = words.size() - program_of(words).size();
    std::string out;
    for (const auto& word : words.first(before)) {
        const auto at = command.find_first_not_of(' ');
        if (!command.substr(at).starts_with(word)) { // quoted: as it stands, then
            return out + std::string{command};
        }
        command.remove_prefix(at + word.size());
        if (word.contains('=') && !word.starts_with('-')) {
            out += word + " ";
        }
    }
    return out +
           std::string{command.substr(std::min(command.size(), command.find_first_not_of(' ')))};
}

} // namespace

std::optional<std::chrono::milliseconds> time_of(std::string_view result) {
    const auto row = result.substr(0, result.find('\n'));
    const auto open = row.find(" (");
    if (!row.starts_with("exit=") || open == row.npos || !row.ends_with(" ms)")) {
        return std::nullopt;
    }
    std::chrono::milliseconds::rep ms = 0;
    const auto digits = row.substr(open + 2);
    const auto [_, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), ms);
    return ec == std::errc{} ? std::optional{std::chrono::milliseconds{ms}} : std::nullopt;
}

std::string in_seconds(std::chrono::milliseconds took) {
    const auto s = std::chrono::duration<double>(took).count();
    return s < 9.95 ? std::format("{:.1f} s", s) : std::format("{:.0f} s", s);
}

std::optional<LoneCommand> lone_command(const EndedCall& call) {
    const auto code = agent::bash_exit_code(call.result);
    const auto commands = commands_of(call.line);
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto text = commands[i].text;
        // More commands inside it, a script nobody can name, or time that is not the line's.
        if (text.contains("$(") || text.contains('`') || text.contains("<(") ||
            text.contains("<<") || text.contains('\n') || commands[i].then == Then::background) {
            return std::nullopt;
        }
        const auto words = words_of(bare(text));
        const auto program = program_of(words); // none in `> out.txt`
        if (program.empty() || quick(program.front())) {
            continue;
        }
        if (found) {
            return std::nullopt;
        }
        found = i;
    }
    if (!found || !code) {
        return std::nullopt;
    }
    const auto text = bare(commands[*found].text);
    const auto words = words_of(text);
    const auto place = dirs_of(commands)[*found];
    const auto dir = call.shown ? call.shown(place) : place;
    LoneCommand out{.name = without_runners(text, words),
                    .exit = LineExits(commands, *code, printed_by(call.result)).of(*found)};
    if (!dir.empty()) {
        out.name = std::format("cd {} && {}", dir, out.name);
    }
    return out;
}

} // namespace lol::app
