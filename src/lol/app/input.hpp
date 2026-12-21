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

// Text from outside (stdin, argv) made UTF-8 at the boundary: each byte that starts no character
// becomes U+FFFD. A Latin-1 byte would make every request invalid JSON, and the stored message
// unreadable by `lol -c`. `replaced`: one did, which the caller says on stderr.
struct Utf8Text {
    std::string text;
    bool replaced = false;
};

[[nodiscard]] Utf8Text as_utf8(std::string text);

// How long a run waits for stdin before it says so: a CI job that leaves stdin open looks hung.
inline constexpr std::chrono::seconds kStdinPatience{3};

// Reads all of fd 0 when it is not a terminal; empty when it is one. Nothing tells a slow producer
// from a pipe nobody will ever write to, so it waits for the end, and calls `waiting` once when
// kStdinPatience passes with nothing to read. Fails on a read error, or past `max_bytes` (the model
// would only see a truncated mess). `stop_fd`, when not -1, is waited on with stdin: once it is
// readable (a signal arrived), the read ends with kStdinStopped.
[[nodiscard]] std::expected<std::string, std::string>
read_piped_stdin(std::size_t max_bytes, const std::function<void()>& waiting, int stop_fd = -1);

inline constexpr std::string_view kStdinStopped = "stopped while waiting for stdin";

} // namespace lol::app
