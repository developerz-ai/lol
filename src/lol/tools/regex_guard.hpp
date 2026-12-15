#pragma once

// Refuses patterns a backtracking engine cannot finish (mcp-fs-tricks FS/OS 36): a repeated group
// that itself repeats, `(a+)+`, `(\w*)*`, `(x+y?)+$`. Boost.Regex cannot be interrupted mid-match,
// so one such pattern would pin a core. rg is linear-time and needs no guard.

#include <expected>
#include <string>
#include <string_view>

namespace lol::tools::search {

// ok, or the reason with what to write instead.
[[nodiscard]] std::expected<void, std::string> check_regex(std::string_view pattern);

} // namespace lol::tools::search
