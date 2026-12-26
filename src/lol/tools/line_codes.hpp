#pragma once

#include "lol/guards/shell.hpp"

#include <functional>
#include <string>
#include <string_view>

// How each command of a shell line ended. A line has one exit code, that of its last command:
// `npm test | tail -5; git status` ends with 0 however the tests went.
namespace lol::tools {

// The shell text that goes in front of `line`, and `kSayCodes` into its EXIT trap: the output then
// ends in a row like `[exit codes: npm 1 | tail 0; git 0]`, `-` for a command that did not run.
// Empty where nothing is hidden: every check stands where the line's own code, or that of its last
// pipe, tells. Empty too for a line that is more than plain commands joined by `;`, `&&`, `||`, `|`
// or a new line (a loop, a function, a subshell, `[[ a && b ]]`, a `source`): which of its commands
// ran, and how often, is not known before. And where bash runs something else than was read here,
// no row comes. `is_check` gets the words of a command from its program on.
[[nodiscard]] std::string note_codes(std::string_view line,
                                     const std::function<bool(const guards::Words&)>& is_check);

// The name that a command has in that row: `npx`, `A=` for an assignment; empty for one that no
// part of its text names (`> file`, `$CMD`), and a line with such a command gets no row.
[[nodiscard]] std::string name_of(const guards::Words& command);

// Whether the line sends what the shell itself prints from there on somewhere else: `exec > log`.
[[nodiscard]] bool moves_its_output(std::string_view line);

inline constexpr std::string_view kSayCodes = "__lol_say; ";

} // namespace lol::tools
