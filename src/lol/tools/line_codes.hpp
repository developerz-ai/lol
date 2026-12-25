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
// pipe, tells. Empty too for a line that is not straight (a loop, a function, a subshell): which
// of its commands ran, and how often, is not known before. `is_check` gets the words of a command
// from its program on.
[[nodiscard]] std::string note_codes(std::string_view line,
                                     const std::function<bool(const guards::Words&)>& is_check);

inline constexpr std::string_view kSayCodes = "__lol_say; ";

} // namespace lol::tools
