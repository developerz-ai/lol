#pragma once

#include "lol/config/env.hpp"
#include "lol/config/error.hpp"
#include "lol/config/fd.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <utility>

namespace lol::config {

// Where every session's scratchpad lives (docs/idea/07-storage.md § Where):
// `$TMPDIR/lol-<uid>/scratchpad` (`/tmp` when TMPDIR is unset). The uid, because a shared
// `/tmp/lol` could be made, or symlinked, by another user first. Pure: creates nothing.
[[nodiscard]] std::filesystem::path scratchpads_root(const EnvLookup& env);

// What every scratchpad of a session starts with: `<hash of lol_dir>-<session>`. The hash,
// because session ids are per lol.db: a second home (a test's, a HOME=… run) must never empty
// this one's, and the daily maintenance of one home sweeps only its own.
[[nodiscard]] std::string scratchpad_name(std::int64_t session,
                                          const std::filesystem::path& lol_dir);

// `root` (`lol-<uid>/scratchpad`) opened, when it and its parent are real directories of this
// user's closed to others; an empty Fd when not (a symlink, another user's, missing).
[[nodiscard]] Fd open_scratchpads(const std::filesystem::path& root);

// Removes the directory `dir` is open on: its contents through `dir` (each entry unlinked, a
// symlink never followed, a subdirectory emptied the same way up to 16 levels down), then the
// name `name` in `at`, only while that name is still that directory (same device and inode): a
// directory moved there in its place is never touched. Nothing when `dir` is not this user's.
// Async-signal-safe and allocation-free: the process guard runs it in a forked child.
void remove_dir(int at, const char* name, int dir) noexcept;

// A session's scratchpad: the directory for its throwaway scripts and temp files, outside the
// repo. A new one on every open, never reused (a resume too), so nothing that deletes an old one
// can reach it; 0700 at every level; gone with everything in it when the owner goes.
class Scratchpad {
public:
    // `<root>/<name>-XXXXXX/` when `<root>`'s parent (`lol-<uid>`) and `<root>` are real
    // directories of ours (made 0700 when missing, closed to others when open). Else, a symlink
    // or another user's directory there, no scratchpad: the error says why.
    [[nodiscard]] static std::expected<Scratchpad, Error> open(const std::filesystem::path& root,
                                                               const std::string& name);

    Scratchpad(Scratchpad&&) noexcept = default;
    Scratchpad& operator=(Scratchpad&&) = delete;
    Scratchpad(const Scratchpad&) = delete;
    Scratchpad& operator=(const Scratchpad&) = delete;
    ~Scratchpad();

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    Scratchpad(Fd root, Fd dir, std::filesystem::path path)
        : root_(std::move(root)), dir_(std::move(dir)), path_(std::move(path)) {}

    Fd root_; // the directory it is made in
    Fd dir_;  // it: what the destructor empties, wherever its name went
    std::filesystem::path path_;
};

} // namespace lol::config
