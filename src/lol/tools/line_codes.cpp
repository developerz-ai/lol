#include "lol/tools/line_codes.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <ranges>

namespace lol::tools {

namespace {

using guards::Link;
using guards::Parsed;
using guards::Words;

// After one of these the shell does not go on to the next command of the line, or runs some that
// are not on it. `set -x` would print the walk itself.
bool leaves_the_line(const Words& words) {
    static constexpr std::array<std::string_view, 7> kLeave{
        "eval", "exec", "exit", "logout", "return", "shopt", "trap"};
    const auto at = guards::command_index(words);
    if (at >= words.size()) {
        return false;
    }
    const auto rest =
        std::ranges::subrange(words.begin() + static_cast<std::ptrdiff_t>(at) + 1, words.end());
    return std::ranges::contains(kLeave, std::string_view(words[at])) ||
           (words[at] == "set" && std::ranges::any_of(rest, [](const std::string& option) {
                return option == "functrace" || option == "xtrace" || option == "verbose" ||
                       (option.size() > 1 && option.find_first_of("-+") == 0 &&
                        option.find_first_of("Tvx") != option.npos);
            }));
}

bool straight(const Parsed& line) {
    return !line.nested && !line.open && !std::ranges::contains(line.links, Link::background) &&
           std::ranges::none_of(line.commands, [](const Words& words) {
               return guards::opens_block(words) || leaves_the_line(words);
           });
}

// Whether a check stands where neither the line's exit code nor the row the bash tool prints for
// the last pipe tells of it: all they tell of is that pipe, and what `&&` joins to it.
bool hides_a_check(const Parsed& line, const std::function<bool(const Words&)>& is_check) {
    auto told = line.commands.size() - 1; // from here on
    while (told > 0 && line.pipes(told - 1)) {
        --told;
    }
    while (told > 0 && line.links[told - 1] == Link::and_then &&
           (told < 2 || !line.pipes(told - 2))) {
        --told;
    }
    return std::ranges::any_of(line.commands | std::views::take(told), [&](Words words) {
        words.erase(words.begin(),
                    words.begin() + static_cast<std::ptrdiff_t>(guards::command_index(words)));
        return !words.empty() && is_check(words);
    });
}

// `npx`, `A=` for an assignment; what the row could not hold is `command`, and so is `> file`.
std::string name_of(const Words& words) {
    if (words.empty()) {
        return "command";
    }
    const auto at = guards::command_index(words);
    const std::string_view word = at < words.size() ? words[at] : words.back();
    const auto name =
        at < words.size() ? guards::basename(word) : word.substr(0, word.find('=') + 1);
    const auto plain = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view{"._+-=[@"}.contains(c);
    };
    return !name.empty() && std::ranges::all_of(name, plain) ? std::string(name) : "command";
}

std::string_view between(Link link) {
    switch (link) {
    case Link::and_then:
        return " && ";
    case Link::or_else:
        return " || ";
    case Link::pipe:
        return " | ";
    default:
        return "; ";
    }
}

// Bash runs a DEBUG trap before every simple command, each one of a pipe too, and has the codes of
// what ended last. So the walk counts along: __lol_w the names, __lol_j what stands behind each;
// [__lol_b, __lol_e) is the pipe at work, __lol_n how many of its commands begin yet, __lol_g what
// stood behind the one before. A pipe of another length than expected is a line read wrong, and
// then nothing is said.
constexpr std::string_view kWalk =
    R"(__lol_c=(); __lol_b=0; __lol_e=0; __lol_n=0; __lol_g="; "; __lol_x=; )"
    R"(__lol_step() { local r="$1" i; shift; )"
    R"(if [ "$__lol_n" -gt 0 ]; then __lol_n=$((__lol_n-1)); return 0; fi; )"
    R"(if [ "$__lol_e" -gt "$__lol_b" ]; then )"
    R"(if [ "$#" -ne $((__lol_e-__lol_b)) ]; then __lol_x=1; __lol_n=1000000000; return 0; fi; )"
    R"(while [ "$__lol_b" -lt "$__lol_e" ]; do )"
    R"(__lol_c[$__lol_b]="$1"; shift; __lol_b=$((__lol_b+1)); done; fi; )"
    R"(while [ "$__lol_e" -lt "${#__lol_w[@]}" ]; do i="$__lol_e"; )"
    R"(while [ "${__lol_j[$i]}" = " | " ]; do i=$((i+1)); done; )"
    R"(case "$__lol_g$r" in " && 0"|" || "[1-9]*|"; "*) )"
    R"(__lol_n=$((i-__lol_e)); __lol_e=$((i+1)); __lol_g="${__lol_j[$i]}"; return 0;; esac; )"
    R"(__lol_e=$((i+1)); __lol_b="$__lol_e"; __lol_g="${__lol_j[$i]}"; done; }; )"
    R"(__lol_say() { trap - DEBUG; [ -z "$__lol_x" ] || return 0; local i o=; )"
    R"(for i in "${!__lol_w[@]}"; do o="$o${__lol_w[$i]} ${__lol_c[$i]--}${__lol_j[$i]}"; done; )"
    R"(echo "[exit codes: $o]"; }; )";
constexpr std::string_view kWatch = R"(trap '__lol_step "$?" "${PIPESTATUS[@]}"' DEBUG)";

} // namespace

std::string note_codes(std::string_view line, const std::function<bool(const Words&)>& is_check) {
    const auto parsed = guards::parse_commands(line);
    if (parsed.commands.size() < 2 || !straight(parsed) || !hides_a_check(parsed, is_check)) {
        return {};
    }
    std::string names;
    std::string joints;
    for (std::size_t i = 0; i < parsed.commands.size(); ++i) {
        const bool last = i + 1 == parsed.commands.size();
        names += std::format("'{}' ", name_of(parsed.commands[i])); // a bare `[` opens an index
        joints += std::format("'{}' ", last ? "" : between(parsed.links[i]));
    }
    // Bash 3.2, macOS's own, forgets a pipe's codes in a trap: a line that reads them itself is let
    // be there, and gets no row.
    const auto watch =
        line.contains("PIPESTATUS")
            ? std::format(R"(if [ "${{BASH_VERSINFO[0]}}" -lt 4 ]; then __lol_x=1; else {}; fi)",
                          kWatch)
            : std::string(kWatch);
    return std::format("__lol_w=({}); __lol_j=({}); {}{}", names, joints, kWalk, watch);
}

} // namespace lol::tools
