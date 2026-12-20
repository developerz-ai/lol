#pragma once

#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

namespace lol::config {
class Scrubber;
}

// lol's own log: ~/.lol/logs/lol.log, rotated 5 × 5 MB, every line scrubbed of keys and written
// at once, so a killed lol keeps its log. Never stdout or stderr: in the REPL that would corrupt
// the status line (CLAUDE.md § Preventive rules). Lines before open() (the reaper's, a key's
// warning: the scrubber needs the keys first) are held, the last 64, and written first by the
// open() that follows, scrubbed with its scrubber; close() drops what is held.
namespace lol::app::log {

// Opens the log under `dir`. When it is open already, only the scrubber counts: it is added to the
// ones before it, so no session's key is logged, whichever session logs it. They stay
// after close(), for lines already on their way.
[[nodiscard]] std::expected<void, std::string> open(const std::filesystem::path& dir,
                                                    const config::Scrubber& scrubber);
// Later lines are held for the next open(), like those before the first; what is held now is
// dropped. Idempotent.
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
