#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

// `xargs <args>`: how it cuts what it reads, and where its program stands.
struct XargsLine {
    explicit XargsLine(const std::vector<std::string>& args);

    // The arguments it makes of a name on its input.
    [[nodiscard]] std::vector<std::string> words_of(std::string_view name) const;

    std::size_t program = 0;         // among the args
    std::string_view cuts = " \t\n"; // none: each NUL ends a name
    bool quotes = true;              // quotes and backslashes are taken off
    std::string marker{};            // -I: where the name goes
    bool known = true;               // false: it reads a file, or is cut in another way
};

// Does this command (its program at `at`: `grep`, `sort`, …) only drop or order the lines of its
// input? With another option, or a file to read, it may print anything.
[[nodiscard]] bool passes_lines(const std::vector<std::string>& words, std::size_t at);

} // namespace lol::guards
