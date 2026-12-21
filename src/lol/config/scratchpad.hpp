#pragma once

#include "lol/config/env.hpp"
#include "lol/config/error.hpp"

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

// A session's directory in the root: `<session>-<hash of lol_dir>`. The hash, because session ids
// are per lol.db: a second home (a test's, a HOME=… run) must never empty this one's, and the
// daily maintenance of one home sweeps only its own.
[[nodiscard]] std::string scratchpad_name(std::int64_t session,
                                          const std::filesystem::path& lol_dir);

// Whether `dir` is a directory of this user's, closed to everyone else, and not a symlink.
[[nodiscard]] bool own_private_dir(const std::filesystem::path& dir);

// A session's scratchpad: the directory for its throwaway scripts and temp files, outside the
// repo. Fresh and empty when opened (a resumed session's leftovers go), 0700 at both levels; gone
// with everything in it when the owner goes: a symlink inside is unlinked, never followed.
class Scratchpad {
public:
    // `<root>/<name>/` when `<root>`'s parent (`lol-<uid>`) and `<root>` are real directories
    // of ours (made 0700 when missing, closed to others when open). Else, a symlink or another
    // user's directory there, `<fallback>/scratchpad/<name>/`, and refused() says why.
    [[nodiscard]] static std::expected<Scratchpad, Error>
    open(const std::filesystem::path& root,
         const std::filesystem::path& fallback,
         const std::string& name);

    Scratchpad(Scratchpad&& other) noexcept;
    Scratchpad& operator=(Scratchpad&&) = delete;
    Scratchpad(const Scratchpad&) = delete;
    Scratchpad& operator=(const Scratchpad&) = delete;
    ~Scratchpad();

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

    // Why the root was not used; empty when it was.
    [[nodiscard]] const std::string& refused() const { return refused_; }

private:
    Scratchpad(std::filesystem::path path, std::string refused)
        : path_(std::move(path)), refused_(std::move(refused)) {}

    std::filesystem::path path_;
    std::string refused_;
};

} // namespace lol::config
