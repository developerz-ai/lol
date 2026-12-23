#pragma once

#include <cstddef>
#include <string>
#include <string_view>

// What a run changed, as the judge reads it (docs/idea/15 § 4): the lines of each file, and of a
// test file which tests it brings. A judge that sees only that a file was written sends finished
// work back to have it looked at, and lets a hole in it pass.
namespace lol::agent {

inline constexpr std::size_t kChangeShown = std::size_t{24} * 1024; // of all files together

// `diff`: a unified diff. The files that fit `room` whole, the small ones first; the others are
// named, never cut: half a file reads like one that lacks the rest.
[[nodiscard]] std::string change_shown(std::string_view diff, std::size_t room = kChangeShown);

// A file git does not know yet, as the diff that adds it.
[[nodiscard]] std::string new_file_diff(std::string_view path, std::string_view text);

// Each line behind a mark, so that none passes for a row or a section of the evidence.
[[nodiscard]] std::string quoted_output(std::string_view output);

} // namespace lol::agent
