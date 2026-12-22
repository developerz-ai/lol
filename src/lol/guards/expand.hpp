#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the shell makes of a word before a program gets it. The quotes are gone by here, so the word
// as it stands is always one of the answers.
namespace lol::guards {

// `~`, `~/x` and `{a,b}`. nullopt: more alternatives than anyone writes.
[[nodiscard]] std::optional<std::vector<std::string>> unfolded(std::string_view word);

// The word, and what its `*`, `?` and `[` find from `dir`, also behind links.
[[nodiscard]] std::vector<std::string> globbed(const std::string& word,
                                               const std::filesystem::path& dir);

} // namespace lol::guards
