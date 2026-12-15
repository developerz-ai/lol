#pragma once

#include "lol/config/error.hpp"

#include <chrono>
#include <expected>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace lol::config {

// Watches files (config.toml, .mcp.json, ~/.lol/mcp.json) for edits, debounced: a burst of writes
// (an editor's save, `lol init`) is reported once. Linux inotify on the parent directory, so
// atomic saves (write temp + rename) and files created later are seen. Owns the inotify fd.
class FileWatcher {
public:
    [[nodiscard]] static std::expected<FileWatcher, Error>
    create(std::chrono::milliseconds debounce = std::chrono::milliseconds{50});

    FileWatcher(FileWatcher&& other) noexcept;
    FileWatcher& operator=(FileWatcher&& other) noexcept;
    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;
    ~FileWatcher();

    // Watches `file`; it may not exist yet, its directory must.
    [[nodiscard]] std::expected<void, Error> add(const std::filesystem::path& file);

    // Readable when an event is pending: hand it to an event loop, then call wait(0ms).
    [[nodiscard]] int fd() const { return fd_; }

    // Waits up to `timeout` for a watched file to change, then until `debounce` passes with no
    // further event (at most 20 periods). Returns the changed files (sorted, unique); empty on
    // timeout.
    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, Error>
    wait(std::chrono::milliseconds timeout);

private:
    FileWatcher(int fd, std::chrono::milliseconds debounce) : fd_{fd}, debounce_{debounce} {}

    // Reads every pending event; adds watched files that changed to `changed`.
    [[nodiscard]] std::expected<void, Error> drain(std::set<std::filesystem::path>& changed);

    // Polls the fd; true when readable.
    [[nodiscard]] std::expected<bool, Error> readable(std::chrono::milliseconds timeout) const;

    struct Dir {
        std::filesystem::path path;
        std::set<std::string> names;
    };

    int fd_ = -1;
    std::chrono::milliseconds debounce_;
    std::map<int, Dir> dirs_; // watch descriptor → directory and the file names watched in it
};

} // namespace lol::config
