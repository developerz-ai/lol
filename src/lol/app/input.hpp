#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace lol::app {

// Stdin is input (01-cli.md): `git diff | lol -p "review this"`. The piped text goes after the
// prompt in a <stdin> block, so the model can tell the ask from the material.
[[nodiscard]] std::string with_stdin(std::string_view prompt, std::string_view piped);

// Reads all of fd 0 when it is not a terminal; empty when it is one. Fails on a read error,
// or past `max_bytes` (the model would only see a truncated mess).
[[nodiscard]] std::expected<std::string, std::string> read_piped_stdin(std::size_t max_bytes);

} // namespace lol::app
