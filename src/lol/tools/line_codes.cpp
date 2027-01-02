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

// `set` with nothing but options the walk works under: `set -x` would print it, `set -a` export its
// variables, `set -o posix` read it another way.
bool plain_set(const Words& words, std::size_t at) {
    static constexpr std::array<std::string_view, 6> kNames{
        "errexit", "errtrace", "noclobber", "noglob", "nounset", "pipefail"};
    for (++at; at < words.size(); ++at) {
        const std::string_view option = words[at];
        if (std::ranges::contains(kNames, option)) {
            continue;
        }
        if (option.size() < 2 || std::string_view("-+").find(option[0]) == option.npos ||
            option.find_first_not_of("CEefou", 1) != option.npos) {
            return false;
        }
    }
    return true;
}

// Commands after which the shell does not go on to the next one of the line, runs some that are not
// on it, or writes somewhere else: what they do is not seen from here.
bool leaves_the_line(const Words& words) {
    static constexpr std::array<std::string_view, 13> kLeave{"!",
                                                             ".",
                                                             "[[",
                                                             "coproc",
                                                             "enable",
                                                             "eval",
                                                             "exec",
                                                             "exit",
                                                             "logout",
                                                             "return",
                                                             "shopt",
                                                             "source",
                                                             "trap"};
    // Up to the command itself: `command exit`, and `exec > file` that names none.
    const auto at = guards::command_index(words);
    const auto head = words | std::views::take(at + 1);
    return std::ranges::any_of(
               head, [](std::string_view word) { return std::ranges::contains(kLeave, word); }) ||
           (at < words.size() && words[at] == "set" && !plain_set(words, at));
}

// Only commands joined by `;`, `&&`, `||`, `|` or a new line, each with a name.
bool straight(const Parsed& line) {
    return !line.nested && !line.open && !std::ranges::contains(line.links, Link::background) &&
           std::ranges::all_of(line.brackets, &std::string::empty) &&
           std::ranges::none_of(line.commands, [](const Words& words) {
               return guards::opens_block(words) || leaves_the_line(words) ||
                      name_of(words).empty();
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
    const auto checks = [&is_check](Words words) {
        words.erase(words.begin(),
                    words.begin() + static_cast<std::ptrdiff_t>(guards::command_index(words)));
        return !words.empty() && is_check(words);
    };
    // `out="$(make test)"; echo "$out"`: an assignment ends as the check in it.
    return std::ranges::any_of(std::views::iota(0UZ, told), [&](std::size_t i) {
        return checks(line.commands[i]) ||
               (guards::command_index(line.commands[i]) == line.commands[i].size() &&
                std::ranges::any_of(guards::simple_commands(line.inside[i]), checks));
    });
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
// stood behind the one before.
// The line was read here, not by bash, and may have been read wrong. So the walk holds each command
// that bash begins (BASH_COMMAND) against the name it expects, and each pipe against its length:
// one mismatch, and nothing is said (__lol_x). Only the last event may differ (__lol_m), that of
// the EXIT trap itself, which still has the name of the command the line ended with.
// `$_` is the line's own (__lol_u): the trap would leave its last word there.
constexpr std::string_view kWalk =
    R"(__lol_u="$_"; __lol_v=; __lol_c=(); __lol_b=0; __lol_e=0; __lol_n=0; __lol_g="; "; )"
    R"(__lol_x=; __lol_m=; )"
    R"(__lol_is() { case "$BASH_COMMAND" in *"$1"*) return 0;; esac; __lol_m=1; return 1; }; )"
    R"(__lol_step() { local __lol_r="$1" __lol_i; [ -z "$__lol_v" ] || __lol_u="$2"; __lol_v=1; shift 2; )"
    R"([ -z "$__lol_m" ] || __lol_x=1; [ -z "$__lol_x" ] || return 0; )"
    R"(if [ "$__lol_n" -gt 0 ]; then )"
    R"(__lol_is "${__lol_w[$((__lol_e-__lol_n))]}" || __lol_x=1; __lol_n=$((__lol_n-1)); return 0; fi; )"
    R"(if [ "$__lol_e" -gt "$__lol_b" ]; then )"
    R"(if [ "$#" -ne $((__lol_e-__lol_b)) ]; then __lol_x=1; return 0; fi; )"
    R"(while [ "$__lol_b" -lt "$__lol_e" ]; do )"
    R"(__lol_c[$__lol_b]="$1"; shift; __lol_b=$((__lol_b+1)); done; fi; )"
    R"(while [ "$__lol_e" -lt "${#__lol_w[@]}" ]; do __lol_i="$__lol_e"; )"
    R"(while [ "${__lol_j[$__lol_i]}" = " | " ]; do __lol_i=$((__lol_i+1)); done; )"
    R"(case "$__lol_g$__lol_r" in " && 0"|" || "[1-9]*|"; "*) )"
    R"(__lol_is "${__lol_w[$__lol_e]}" || return 0; __lol_n=$((__lol_i-__lol_e)); )"
    R"(__lol_e=$((__lol_i+1)); __lol_g="${__lol_j[$__lol_i]}"; return 0;; esac; )"
    R"(__lol_e=$((__lol_i+1)); __lol_b="$__lol_e"; __lol_g="${__lol_j[$__lol_i]}"; done; )"
    R"(__lol_is '__lol' || return 0; }; )"
    R"(__lol_say() { trap - DEBUG; local __lol_i __lol_o=; )"
    R"([ -z "${__lol+x}" ] || [ "$__lol_e" -eq "${#__lol_w[@]}" ] || __lol_x=1; )"
    R"([ -z "$__lol_x" ] || return 0; )"
    R"(for __lol_i in "${!__lol_w[@]}"; do )"
    R"(__lol_o="$__lol_o${__lol_w[$__lol_i]} ${__lol_c[$__lol_i]--}${__lol_j[$__lol_i]}"; done; )"
    R"(echo "[exit codes: $__lol_o]"; }; )";
constexpr std::string_view kWatch =
    R"(trap '__lol_step "$?" "$_" "${PIPESTATUS[@]}"; : "$__lol_u"' DEBUG)";

} // namespace

std::string name_of(const guards::Words& command) {
    if (command.empty()) {
        return {};
    }
    const auto at = guards::command_index(command);
    const std::string_view word = at < command.size() ? command[at] : command.back();
    const auto set = at < command.size() ? word.npos : word.find('='); // of an assignment alone
    const auto name = set == word.npos ? guards::basename(word) : word.substr(0, set + 1);
    const auto plain = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view{"._+-=[@"}.contains(c);
    };
    return std::ranges::all_of(name, plain) ? std::string(name) : std::string();
}

bool moves_its_output(std::string_view line) {
    return std::ranges::any_of(guards::simple_commands(line), [](const Words& words) {
        return std::ranges::contains(words | std::views::take(guards::command_index(words)),
                                     "exec");
    });
}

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
    return std::format("{}__lol_w=({}); __lol_j=({}); {}", kWalk, names, joints, watch);
}

} // namespace lol::tools
