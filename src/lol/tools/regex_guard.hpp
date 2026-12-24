#pragma once

// What a pattern says about itself, read without an engine.
// check_regex refuses patterns a backtracking engine cannot finish (mcp-fs-tricks FS/OS 36): a
// repeated group that itself repeats, `(a+)+`, `(\w*)*`, `(x+y?)+$`. Boost.Regex cannot be
// interrupted mid-match, so one such pattern would pin a core. rg is linear-time and needs no
// guard.

#include <expected>
#include <string>
#include <string_view>

namespace lol::tools::search {

// ok, or the reason with what to write instead.
[[nodiscard]] std::expected<void, std::string> check_regex(std::string_view pattern);

// The longest text that every match of the pattern holds as it stands, for a case-sensitive search:
// a line without it cannot match, and finding it is many times as fast as the engine. "" when there
// is none, or none this can be sure of (`a|b`, inline flags).
[[nodiscard]] std::string required_literal(std::string_view pattern);

} // namespace lol::tools::search
