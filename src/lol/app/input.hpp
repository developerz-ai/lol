#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <string>
#include <string_view>

namespace lol::app {

// Stdin is input (01-cli.md): `git diff | lol -p "review this"`. The piped text goes after the
// prompt in a <stdin> block, so the model can tell the ask from the material.
[[nodiscard]] std::string with_stdin(std::string_view prompt, std::string_view piped);

// How long a run waits for stdin before it says so: a CI job that leaves stdin open looks hung.
inline constexpr std::chrono::seconds kStdinPatience{3};

// Reads all of fd 0 when it is not a terminal; empty when it is one. Nothing tells a slow producer
// from a pipe nobody will ever write to, so it waits for the end, and calls `waiting` once when
// kStdinPatience passes with nothing to read. Fails on a read error, or past `max_bytes` (the model
// would only see a truncated mess).
[[nodiscard]] std::expected<std::string, std::string>
read_piped_stdin(std::size_t max_bytes, const std::function<void()>& waiting);

} // namespace lol::app
