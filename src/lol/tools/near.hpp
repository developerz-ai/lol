#pragma once

// Near-miss suggestions for tool errors: the closest names to one the model got slightly wrong
// (a path, a symbol, a server), so an error can say the corrected call instead of just "not found".

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

// Edit distance (insert, delete, substitute, swap two neighbours) ignoring ASCII case, or nullopt
// once it would pass `limit`: O(|a| × |b|) at worst, three rows of stack state per call.
[[nodiscard]] std::optional<std::size_t>
near_distance(std::string_view a, std::string_view b, std::size_t limit);

// Up to `n` candidates within max(2, |want| / 3) edits of `want`, or sharing a prefix of 3+
// characters with it (ranked after every edit match), closest first, then shorter, then by name.
// Exact matches are left out: the caller already knows they do not apply.
[[nodiscard]] std::vector<std::string>
nearest(std::string_view want, std::span<const std::string> candidates, std::size_t n = 3);

// For a path that does not exist: the deepest existing ancestor, then for each missing component
// the nearest entry there. nullopt when a component has no near entry.
[[nodiscard]] std::optional<std::filesystem::path>
nearest_path(const std::filesystem::path& missing);

} // namespace lol::tools
