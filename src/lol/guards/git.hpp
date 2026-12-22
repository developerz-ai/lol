#pragma once

// What the guards know of git without running it: a `git` call read from its words, and the
// checkout a directory is in. Internal to src/lol/guards.

#include "lol/guards/shell.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace lol::guards {

struct GitCall {
    std::filesystem::path dir; // after -C
    bool dir_known = true;     // false: only the shell can tell what a -C names
    std::string sub;
    Words args;
};

[[nodiscard]] std::optional<GitCall> git_call(const Words& w, const std::filesystem::path& cwd);

// `GIT_DIR=…` and the like: git then reads another repository or index than the one lol looks at.
[[nodiscard]] bool points_git_elsewhere(const std::string& word);

// Is `p` in `dir`, or `dir` itself? By their parts alone.
[[nodiscard]] bool under(const std::filesystem::path& p, const std::filesystem::path& dir);

// The branch HEAD of the checkout at `root` is on; empty when detached or unreadable.
[[nodiscard]] std::string read_head_branch(const std::filesystem::path& root);

[[nodiscard]] bool default_branch(std::string_view b);

// The checkout `dir` is in: the nearest directory up from it that holds `.git`.
[[nodiscard]] std::filesystem::path checkout_of(std::filesystem::path dir);

} // namespace lol::guards
