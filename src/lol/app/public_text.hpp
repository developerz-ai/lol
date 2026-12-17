#pragma once

#include <span>
#include <string>
#include <string_view>

// What lol knows, as a public bug report may show it (docs/decisions/011-bug-report.md): an
// allowlist. Each function gives back only text from lol's own fixed lists, and numbers; the rest
// of its input becomes `…`, so nothing private has to be recognised as such.
namespace lol::app {

// The error texts lol knows in `text` (the system's, SQLite's, its own, an HTTP status).
[[nodiscard]] std::string public_error(std::string_view text);

// A message lol logged, without its time and level.
[[nodiscard]] std::string public_log_message(std::string_view message);

// A line of ~/.lol/logs/lol.log; empty when it is none (what a logged command printed over
// several lines).
[[nodiscard]] std::string public_log_line(std::string_view line);

// `router/claude-opus-5-5` → `claude-opus-5-5`; a part that is no known model word is `…`.
[[nodiscard]] std::string public_model(std::string_view ref);

// The name of one of lol's tools, else `…`: a model can call anything.
[[nodiscard]] std::string public_tool(std::string_view name);

// `ubuntu 26.04`, from the text of /etc/os-release.
[[nodiscard]] std::string public_distro(std::string_view os_release);

// The leading `7.0.3` of a version such as `7.0.3-44-custom`.
[[nodiscard]] std::string public_version(std::string_view version);

// `value` when `known` has it, `unset` when empty, else `other`.
[[nodiscard]] std::string public_choice(std::string_view value,
                                        std::span<const std::string_view> known);

// Every message lol logs, the shapes public_log_message() knows. What is filled in: {n} a number,
// {w} one of lol's own words, {e} an error (public_error), {} private. In the order they are
// tried.
[[nodiscard]] std::span<const std::string_view> log_shapes();

} // namespace lol::app
