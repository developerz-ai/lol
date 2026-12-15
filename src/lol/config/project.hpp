#pragma once

#include "lol/config/env.hpp"
#include "lol/config/error.hpp"

#include <expected>
#include <filesystem>
#include <string>

namespace lol::config {

// The git repository containing `dir`: the nearest ancestor (or `dir` itself) holding `.git`
// (a directory, or a file for worktrees and submodules). No git process is spawned.
[[nodiscard]] std::expected<std::filesystem::path, Error>
repo_root(const std::filesystem::path& dir);

// Where lol puts scratch output for `root` (decision 004: never a `.lol/` in a repo):
// `<root>/tmp/lol` when `<root>/tmp/` exists, else `$XDG_CACHE_HOME/lol/<hash of root>`
// (`$HOME/.cache` when XDG_CACHE_HOME is unset). Pure: creates nothing.
[[nodiscard]] std::expected<std::filesystem::path, Error>
scratch_dir(const std::filesystem::path& root, const EnvLookup& env);

// The project's MCP config: `<root>/.mcp.json`.
[[nodiscard]] std::filesystem::path mcp_json(const std::filesystem::path& root);

// 16 hex digits of FNV-1a 64 over the path: a stable short name for per-repo state.
[[nodiscard]] std::string path_hash(const std::filesystem::path& path);

} // namespace lol::config
