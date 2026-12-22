#pragma once

#include "lol/app/command.hpp"
#include "lol/app/error.hpp"
#include "lol/tools/fs.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the worktree files share (worktree.cpp opens, worktree_prune.cpp lets go, worktree_stack.cpp
// follows a merged base): git's answers, small files, a directory's lock. Theirs alone.
namespace lol::app::worktrees {

[[nodiscard]] std::string_view trim(std::string_view s);
[[nodiscard]] std::string tail(std::string_view text, std::size_t max = 2000);

// `git -C <dir> args...`; the result only when git ran (exit code still to be judged).
[[nodiscard]] std::expected<CommandResult, Error> git(const RunCommand& run,
                                                      const std::filesystem::path& dir,
                                                      std::initializer_list<std::string_view> args);
[[nodiscard]] std::expected<CommandResult, Error>
git(const RunCommand& run, const std::filesystem::path& dir, const std::vector<std::string>& args);
// Like git(), but a non-zero exit is an error naming the command and its stderr.
[[nodiscard]] std::expected<std::string, Error>
git_ok(const RunCommand& run,
       const std::filesystem::path& dir,
       std::initializer_list<std::string_view> args);
// `git rev-parse --path-format=absolute <what>` in `dir`; nullopt when `dir` is not in a repo.
[[nodiscard]] std::expected<std::optional<std::filesystem::path>, Error>
rev_parse_path(const RunCommand& run, const std::filesystem::path& dir, std::string_view what);
// Is commit `a` in the history of `b`? false when either is not known here.
[[nodiscard]] std::expected<bool, Error> is_ancestor(const RunCommand& run,
                                                     const std::filesystem::path& dir,
                                                     std::string_view a,
                                                     std::string_view b);

[[nodiscard]] std::expected<std::string, Error> read_file(const std::filesystem::path& path);
[[nodiscard]] std::expected<std::string, Error> read_if_exists(const std::filesystem::path& path);
// Appends `lines` to a file whose current text is `existing`, keeping what is there.
[[nodiscard]] std::expected<void, Error> append_lines(const std::filesystem::path& file,
                                                      std::string_view existing,
                                                      const std::vector<std::string_view>& lines);

// `text` as one word of a shell command.
[[nodiscard]] std::string shell_word(const std::string& text);

// The main checkout of the repo `dir` is in: from inside a linked worktree (`lol -w a`, then a
// worker's own), the one lol's worktrees sit under (<main>/.claude/worktrees/<name>) whose git dir
// is the same, so worktrees never nest: a git dir kept elsewhere (`git init --separate-git-dir`)
// names no checkout, even one called `.git`. From any other linked worktree, the directory its
// `.git` is in. `dir` itself when git cannot say, or the repo has no such checkout (bare).
[[nodiscard]] std::filesystem::path main_checkout(const std::filesystem::path& dir,
                                                  const RunCommand& run);

struct Listed {
    std::filesystem::path path;
    std::string head;
    std::string branch; // without refs/heads/; empty = detached
};

// The worktrees git has of the repo `dir` is in, its main checkout first.
[[nodiscard]] std::expected<std::vector<Listed>, Error>
list_worktrees(const std::filesystem::path& dir, const RunCommand& run);

// The commit a merge open in `tree` brings in; nullopt = none is open. One can be with a clean
// status (`git merge --no-commit -s ours`).
[[nodiscard]] std::optional<std::string> merge_head(const std::filesystem::path& tree,
                                                    const RunCommand& run);

// What "merged" is checked against: `named`, else the remote's HEAD, else its main or master.
[[nodiscard]] std::optional<std::string>
base_ref(const std::filesystem::path& root, const std::string& named, const RunCommand& run);

// Did the branch ever get a commit of its own? Its reflog has the creation, then one entry per
// commit, merge or reset: a single entry is a branch made and never worked on, whose head is an
// ancestor of the base only because it was cut from it.
[[nodiscard]] bool has_own_commits(const std::filesystem::path& tree,
                                   const std::string& branch,
                                   const RunCommand& run);

} // namespace lol::app::worktrees
