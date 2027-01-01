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

// What the worktree files share (worktree.cpp opens, worktree_prune.cpp and worktree_trash.cpp let
// go, worktree_stack.cpp follows a merged base): git's answers, small files, a directory's lock.
// Theirs alone.
namespace lol::app::worktrees {

// In .claude/worktrees/: where a merged worktree waits before it is emptied.
inline constexpr std::string_view kTrash = ".trash";

[[nodiscard]] std::string_view trim(std::string_view s);
// The last bytes of what a program said, whose keys are marked (CommandResult::err).
[[nodiscard]] std::string tail(std::string_view text, std::size_t max = 2000);

// `git -C <dir> args...`; the result only when git ran (exit code still to be judged).
[[nodiscard]] std::expected<CommandResult, Error> git(const RunCommand& run,
                                                      const std::filesystem::path& dir,
                                                      std::initializer_list<std::string_view> args);
[[nodiscard]] std::expected<CommandResult, Error>
git(const RunCommand& run, const std::filesystem::path& dir, const std::vector<std::string>& args);
// Like git(), but a non-zero exit is an error naming the command and its stderr, and so is an
// output lol did not read to its end.
[[nodiscard]] std::expected<std::string, Error>
git_ok(const RunCommand& run,
       const std::filesystem::path& dir,
       std::initializer_list<std::string_view> args);
[[nodiscard]] std::expected<std::string, Error> git_ok(const RunCommand& run,
                                                       const std::filesystem::path& dir,
                                                       const std::vector<std::string>& args);
// `git rev-parse --path-format=absolute <what>` in `dir`; nullopt when `dir` is not in a repo.
[[nodiscard]] std::expected<std::optional<std::filesystem::path>, Error>
rev_parse_path(const RunCommand& run, const std::filesystem::path& dir, std::string_view what);
// Is commit `a` in the history of `b`? false when either is not known here.
[[nodiscard]] std::expected<bool, Error> is_ancestor(const RunCommand& run,
                                                     const std::filesystem::path& dir,
                                                     std::string_view a,
                                                     std::string_view b);

// `path` to read from, when it is a file or leads to one: a pipe that somebody left there would be
// waited for until another program writes into it. None: there is none, or it cannot be read.
[[nodiscard]] tools::UniqueFd open_file(const std::filesystem::path& path);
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

// Is what `commit` brings on `base`: in its history, or as the same patch there to the last blank,
// all of it in one commit (a squash merge, how lol lands its PRs) or commit by commit (a rebase
// merge of a branch without merges)? As of the last fetch.
[[nodiscard]] std::expected<bool, Error> landed(const RunCommand& run,
                                                const std::filesystem::path& dir,
                                                const std::string& commit,
                                                const std::string& base);

// Did the branch ever get a commit of its own? Its reflog has the creation, then one entry per
// commit, merge or reset: a single entry is a branch made and never worked on, whose head is an
// ancestor of the base only because it was cut from it.
enum class Begun { no, yes, unknown }; // unknown: no reflog to tell
[[nodiscard]] Begun
work_begun(const std::filesystem::path& tree, const std::string& branch, const RunCommand& run);

// A commit made on no branch: in this worktree's own history of HEAD (its reflog, which goes with
// it), in no ref's and not in its branch's. What a rebase made on its way is not one.
[[nodiscard]] std::expected<std::optional<std::string>, Error>
stray_commit(const std::filesystem::path& tree, const std::string& branch, const RunCommand& run);

// The name of the worktree at `path` in the trash is free again: a new `lol -w <name>` starts a
// fresh lol/<name>, while this one keeps its work, and its reflog, on lol/trash/<secs>-<name>.
// Nothing when `branch`, the one it is on, is renamed already, or one of the user's.
void free_name(const std::filesystem::path& root,
               const std::filesystem::path& path,
               const std::string& branch,
               const RunCommand& run);

// `dir` with its exclusive flock taken, when no live agent holds its shared one (the Worktrees
// lease): held while the worktree is moved or emptied, so no agent opens it meanwhile and no other
// lol does the same. nullopt = somebody holds it. One that cannot be locked (NFS), or opened,
// counts as free: the other checks still apply.
[[nodiscard]] std::optional<tools::UniqueFd> lock_unless_live(tools::UniqueFd dir);

// Has a process its working directory in `dir`, or its program? As far as this user may see.
[[nodiscard]] bool process_inside(const std::filesystem::path& dir);

// What began in `tree`, or shows in no status of it: asked right before it is moved or emptied.
// `head` = its commit as it was looked at. nullopt = nothing.
[[nodiscard]] std::optional<std::string>
in_use_now(const std::filesystem::path& tree, const std::string& head, const RunCommand& run);

} // namespace lol::app::worktrees
