#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace lol::tools::forge {

// A job log → the lines that matter: every line matching error|failed|panic|assert|✗ with
// `context` lines around it (overlapping windows merged), then the last `tail` lines; a window
// line inside the tail is printed only there, so no line repeats. GitHub's per-line timestamps
// are stripped. Pure.
[[nodiscard]] std::string
digest_log(std::string_view log, std::size_t context = 5, std::size_t tail = 100);

} // namespace lol::tools::forge
