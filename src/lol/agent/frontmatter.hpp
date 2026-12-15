#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::agent {

// The `---`-fenced YAML header every agent ecosystem puts on commands, subagents, skills and
// rules. Only the flat subset those files use: `key: scalar`, `key: [a, b]`, and block lists.
struct Frontmatter {
    std::vector<std::pair<std::string, std::vector<std::string>>> fields;
    std::string_view body; // the text after the closing fence (the whole file when none)

    [[nodiscard]] std::optional<std::string> get(std::string_view key) const;
    [[nodiscard]] std::vector<std::string> list(std::string_view key) const;
};

// Never fails: a file with no or broken frontmatter is all body (it is still knowledge).
[[nodiscard]] Frontmatter parse_frontmatter(std::string_view text);

} // namespace lol::agent
