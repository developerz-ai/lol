#pragma once

// The git queries the search tools share (contracts § 3 grep, glob): what git tracks among the
// prunable names, and the file list the symbol index is keyed by. Each runs one short git process
// through run_command. Outside a repo (or without git) each says so with nullopt (or nullptr), and
// the caller falls back to the walk's own rules; any other failure (a timeout, a broken repo, a
// list too big to hold) is an error the caller reports, never taken for "not a repo".

#include "lol/tools/tool.hpp"
#include "lol/tools/walk.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::gitq {

// The command that git itself names to let it work in a repository that another user owns (a
// checkout mounted into a container: "dubious ownership"), from `said`, its refusal in any
// language. nullopt when it is no such refusal.
[[nodiscard]] std::optional<std::string> safe_directory_command(std::string_view said);

// `git ls-files -z` over the prunable pathspecs → the tracked prunable dirs and files, relative
// to the directory git ran in. Sorted, unique.
[[nodiscard]] search::Tracked parse_tracked(std::string_view ls_files_z);

// `git check-attr -z linguist-generated linguist-vendored` → the paths either attribute marks.
[[nodiscard]] std::vector<std::string> parse_generated(std::string_view check_attr_z);

// What git tracks under `root` among the prunable names, minus what .gitattributes marks
// linguist-generated or linguist-vendored. nullptr outside a repo. Kept until the index changes.
[[nodiscard]] boost::asio::awaitable<
    std::expected<std::shared_ptr<const search::Tracked>, std::string>>
tracked_prunables(std::filesystem::path root, const Ctx& ctx);

// The files under `root` that git tracks though an ignore rule of its own matches them, relative to
// it: a search goes by the rule, so one that finds nothing names these. None outside a repo.
[[nodiscard]] boost::asio::awaitable<std::expected<std::vector<std::string>, std::string>>
tracked_ignored(std::filesystem::path root, const Ctx& ctx);

// One tracked file of `git ls-files -s -z`: its blob id and its path from the repo root. No oid
// for a path in conflict: its contents are the working tree's.
struct IndexedFile {
    std::string oid;
    std::string path;
};

[[nodiscard]] std::vector<IndexedFile> parse_ls_files_stage(std::string_view ls_files_s_z);

// `git status --porcelain=v1 -z --untracked-files=all`: tracked paths whose working tree differs
// from the index (`modified`, read from disk), paths gone from disk (`deleted`) and untracked
// ones. Renames staged in the index name their new path as modified.
struct WorkingChanges {
    std::vector<std::string> modified;
    std::vector<std::string> deleted;
    std::vector<std::string> untracked;
};

[[nodiscard]] WorkingChanges parse_status(std::string_view porcelain_z);

// Both of the above at the repo root (paths from the root). nullopt outside a repo.
struct RepoFiles {
    std::vector<IndexedFile> indexed;
    WorkingChanges changes;
};

[[nodiscard]] boost::asio::awaitable<std::expected<std::optional<RepoFiles>, std::string>>
repo_files(std::filesystem::path repo_root, const Ctx& ctx);

// The files of the checkout at `root` as they lie in the working tree, each path from there and
// ended by a NUL: those git tracks, hidden by a .gitignore or not, and new ones it does not ignore.
// One gone from the disk is among them, and one in conflict up to three times in a row. `below`: no
// others than those of this directory or file ("" = all); `skip`: none of this directory. nullopt
// outside a repo.
[[nodiscard]] boost::asio::awaitable<std::expected<std::optional<std::string>, std::string>>
working_files(std::filesystem::path root, std::string below, std::string skip, const Ctx& ctx);

// The work tree that holds `dir` (`git rev-parse --show-toplevel`): a linked worktree's own root,
// not the main checkout's. nullopt outside a repo.
[[nodiscard]] boost::asio::awaitable<
    std::expected<std::optional<std::filesystem::path>, std::string>>
toplevel(std::filesystem::path dir, const Ctx& ctx);

} // namespace lol::tools::gitq
