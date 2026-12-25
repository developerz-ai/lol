#pragma once

#include "lol/ui/style.hpp"
#include "lol/ui/suggest.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace lol::app {

// A command or a skill the project (or lol itself) brings as a file.
struct FileCommand {
    std::string name;
    std::string takes; // its argument hint, "" = none
    std::string does;  // its description, whole
    bool skill = false;
};

// Every command, as the list under the prompt offers them: lol's own, the most used first, then
// `files` in their order.
[[nodiscard]] std::vector<ui::Command> command_list(std::span<const FileCommand> files);

// `/help`: every command with what it does, one row each, lol's own by what they are for, then
// `files`; the keys last. No row is wider than `width`: a description is cut, a name never is.
[[nodiscard]] std::vector<std::string>
help_rows(std::span<const FileCommand> files, std::size_t width, const ui::Style& style);

} // namespace lol::app
