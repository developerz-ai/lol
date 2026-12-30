#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools::forge {

// A job log → the lines that matter: every line that tells of a failure (output.hpp) with `context`
// lines around it (overlapping windows merged), then the last `tail` lines; a window line inside
// the tail is printed only there, so no line repeats. Past `most` error lines, GitHub's ##[error]
// lines and file:line lines win over the rest, the last over the first, and the cut is said.
// GitHub's per-line timestamps are stripped, a line over 500 bytes is shown as its start, cut
// through no secret (`known`: whose keys). Pure.
[[nodiscard]] std::string digest_log(std::string_view log,
                                     std::size_t context = 5,
                                     std::size_t tail = 100,
                                     std::size_t most = 300,
                                     const config::Scrubber* known = nullptr);

// Whose fault a failed job is, as far as its log tells.
enum class Blame : std::uint8_t {
    change,         // an error line names a file the PR changed, or nothing can be told
    infrastructure, // it ended on a refused pull, the network, a lost runner, a full disk
    unrelated,      // it names none of the PR's files: maybe a flaky test
};

// `changed` = the paths the PR changed; empty when they are not all known. Pure.
[[nodiscard]] Blame blame(std::string_view log, const std::vector<std::string>& changed);

} // namespace lol::tools::forge
