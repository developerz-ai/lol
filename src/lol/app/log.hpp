#pragma once

#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

namespace lol::config {
class Scrubber;
}

// lol's own log: ~/.lol/logs/lol.log, rotated 5 × 5 MB, written by a background thread, every
// line scrubbed of keys. Never stdout or stderr: in the REPL that would corrupt the status line
// (CLAUDE.md § Preventive rules). Before open() (and when it failed) lines are dropped.
namespace lol::app::log {

// Opens the log under `dir`. When it is open, the file stays and the scrubber joins the earlier
// ones: every key any session of this process had is redacted.
[[nodiscard]] std::expected<void, std::string> open(const std::filesystem::path& dir,
                                                    const config::Scrubber& scrubber);
// Flushes and stops the writer thread. Idempotent.
void close();

void write(std::string_view level, std::string_view line);

template <class... Args>
void info(std::format_string<Args...> fmt, Args&&... args) {
    write("info", std::format(fmt, std::forward<Args>(args)...));
}

template <class... Args>
void warn(std::format_string<Args...> fmt, Args&&... args) {
    write("warn", std::format(fmt, std::forward<Args>(args)...));
}

} // namespace lol::app::log
