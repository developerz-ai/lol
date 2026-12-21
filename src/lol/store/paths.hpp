#pragma once

#include "lol/store/error.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace lol::store {

// Where the store keeps its files (docs/idea/07-storage.md § Where). Built from the environment
// once at startup; tests build it from a temp dir so nothing touches the real home.
struct Paths {
    std::filesystem::path home;  // $HOME
    std::filesystem::path cache; // $XDG_CACHE_HOME/lol, else $HOME/.cache/lol
    // $TMPDIR/lol-<uid>/scratchpad: the sessions' scratchpads (config::scratchpads_root)
    std::filesystem::path scratchpads;

    [[nodiscard]] static Result<Paths> from_env();

    // Everything under `home`; the scratchpads under `home/tmp`.
    [[nodiscard]] static Paths under(const std::filesystem::path& home);

    [[nodiscard]] std::filesystem::path lol_dir() const { return home / ".lol"; }

    [[nodiscard]] std::filesystem::path db() const { return lol_dir() / "lol.db"; }

    [[nodiscard]] std::filesystem::path locks() const { return lol_dir() / "locks"; }

    [[nodiscard]] std::filesystem::path logs() const { return lol_dir() / "logs"; }

    // Scratch for a repo: <repo>/tmp/lol when the repo has tmp/, else the cache dir.
    [[nodiscard]] std::filesystem::path scratch(const std::filesystem::path& repo_root) const;
};

// Stable 16-hex-digit FNV-1a hash of a repo root: names its cache dir.
// std::hash is not stable across builds, so it cannot name files that outlive the binary.
[[nodiscard]] std::string repo_hash(std::string_view repo_root);

} // namespace lol::store
