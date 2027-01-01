#include "lol/tools/user_files.hpp"

#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/tool.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace lol::tools {

namespace asio = boost::asio;

namespace {

constexpr std::chrono::milliseconds kGitDeadline{30'000}; // a probe: answers at once or never
constexpr std::size_t kGitOutput = 4UZ * 1024 * 1024;     // 2,000 files are recorded at most

std::string first_word(std::string_view out) {
    return std::string(out.substr(0, out.find_first_of(" \n")));
}

// A git command's output (its first 4 MiB), or why it failed.
asio::awaitable<std::expected<CommandOutput, Failed>> git_out(const Ctx& ctx,
                                                              const std::filesystem::path& root,
                                                              const std::vector<std::string>& env,
                                                              std::vector<std::string> argv,
                                                              std::string input = {}) {
    const auto what = std::format("git {}", argv.at(1));
    auto run = co_await run_command(
        SpawnSpec{.argv = std::move(argv),
                  .cwd = root,
                  .env = env,
                  .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}},
        ctx.services.known(),
        kGitOutput,
        kGitDeadline,
        std::move(input));
    if (!run) {
        co_return std::unexpected(Failed{.why = std::format("{}: {}", what, run.error())});
    }
    if (run->exit_code != 0) {
        const std::string_view said = run->err.shown();
        Failed failed{
            .why = std::format(
                "{}: exit {}: {}", what, run->exit_code, said.substr(0, said.find('\n')))};
        failed.said = std::move(run->err);
        co_return std::unexpected(std::move(failed));
    }
    co_return std::move(*run);
}

bool under_git(const std::filesystem::path& root) {
    std::error_code ec;
    return std::filesystem::exists(root / ".git", ec);
}

std::vector<std::string_view> split(std::string_view text, char end) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        out.push_back(text.substr(0, text.find(end)));
        text.remove_prefix(std::min(text.size(), out.back().size() + 1));
    }
    return out;
}

// Git reads a list of names line by line, and one that starts with a quote as an escaped one.
bool fits_a_line(std::string_view path) {
    return !path.starts_with('"') &&
           std::ranges::none_of(path, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
}

} // namespace

asio::awaitable<std::expected<std::shared_ptr<const guards::UserWork>, std::string>>
still_uncommitted(const Ctx& ctx,
                  std::shared_ptr<const guards::UserWork> work,
                  std::vector<std::string> env) {
    namespace fs = std::filesystem;
    if (work->files.empty() || !work->incomplete.empty() || !under_git(work->root)) {
        co_return work;
    }
    env.emplace_back("GIT_OPTIONAL_LOCKS=0"); // status would write the index back
    const auto git = [&ctx, &work, &env](std::vector<std::string> argv, std::string input) {
        return git_out(ctx, work->root, env, std::move(argv), std::move(input));
    };
    // What differs from HEAD in the index, or from the index on disk, a file's mode included. Not
    // where core.fileMode is off: there each file may look executable, and none would be committed.
    // (each argv named first: GCC 16 crashes on a braced list inside a co_await's call)
    std::vector<std::string> status{
        "git", "status", "--porcelain", "-z", "--no-renames", "--untracked-files=no"};
    const auto differs = co_await git(std::move(status), {});
    if (!differs) {
        co_return std::unexpected(differs.error().why);
    }
    if (differs->truncated) {
        co_return std::unexpected(std::string("git status: more than 4 MiB of changed files"));
    }
    std::set<std::string_view> dirty;
    for (const auto row : split(differs->out, '\0')) {
        dirty.insert(row.substr(std::min<std::size_t>(row.size(), 3))); // behind `XY `
    }
    std::vector<std::string_view> there;
    std::vector<std::string_view> gone;
    std::string at_head;
    std::string on_disk;
    for (const auto& file : work->files) {
        if (dirty.contains(file.path) || !fits_a_line(file.path)) {
            continue;
        }
        std::error_code ec;
        const auto type = fs::symlink_status(work->root / file.path, ec).type();
        if (type == fs::file_type::regular) {
            there.emplace_back(file.path);
            on_disk += file.path + "\n";
        } else if (type == fs::file_type::not_found) {
            gone.emplace_back(file.path);
        }
    }
    if (there.empty() && gone.empty()) {
        co_return work;
    }
    for (const auto* files : {&there, &gone}) {
        for (const auto path : *files) {
            at_head += std::format("HEAD:{}\n", path);
        }
    }
    std::vector<std::string> ask{"git", "cat-file", "--batch-check=%(objecttype) %(objectname)"};
    const auto heads = co_await git(std::move(ask), std::move(at_head));
    if (!heads) {
        co_return std::unexpected(heads.error().why);
    }
    // Of the bytes as they are. Status takes a file for unchanged that a filter makes the same (a
    // notebook without its outputs), or that git was told not to look at: HEAD has not all of it.
    std::expected<CommandOutput, Failed> hashes;
    if (!there.empty()) {
        std::vector<std::string> hash{"git", "hash-object", "--no-filters", "--stdin-paths"};
        hashes = co_await git(std::move(hash), std::move(on_disk));
    }
    if (!hashes) {
        co_return std::unexpected(hashes.error().why);
    }
    const auto head = split(heads->out, '\n');
    const auto disk = split(hashes->out, '\n');
    if (head.size() != there.size() + gone.size() || disk.size() != there.size()) {
        co_return std::unexpected(std::string("git cat-file, git hash-object: not a line for each "
                                              "file"));
    }
    std::set<std::string_view> committed;
    for (std::size_t i = 0; i < there.size(); ++i) {
        if (head[i] == std::format("blob {}", disk[i])) {
            committed.insert(there[i]);
        }
    }
    for (std::size_t i = 0; i < gone.size(); ++i) {
        if (head[there.size() + i].ends_with(" missing")) {
            committed.insert(gone[i]);
        }
    }
    if (committed.empty()) {
        co_return work;
    }
    auto left = std::make_shared<guards::UserWork>(*work);
    std::erase_if(left->files, [&committed](const guards::UserFile& file) {
        return committed.contains(file.path);
    });
    co_return left;
}

asio::awaitable<std::expected<std::string, std::string>>
keep_index(const Ctx& ctx, const std::filesystem::path& root, std::vector<std::string> env) {
    if (!under_git(root)) {
        co_return std::string();
    }
    // The commit is lol's backup, never published: any identity does, the user's may be unset.
    for (const auto* e : {"LC_ALL=C",
                          "GIT_OPTIONAL_LOCKS=0",
                          "GIT_AUTHOR_NAME=lol",
                          "GIT_AUTHOR_EMAIL=lol@localhost",
                          "GIT_COMMITTER_NAME=lol",
                          "GIT_COMMITTER_EMAIL=lol@localhost"}) {
        env.emplace_back(e);
    }
    const auto cannot = [](std::string_view why) {
        return std::format("not run: the user's staged changes could not be kept first ({}). "
                           "Move the files out of the way by name instead.",
                           why);
    };
    const auto git = [&ctx, &root, &env](std::vector<std::string> argv) {
        return git_out(ctx, root, env, std::move(argv));
    };
    // With HEAD: the index and the working files as one stash commit. Without (an unborn
    // branch): `stash create` refuses, and the index alone is kept, as a root commit of its tree;
    // the working files are in kept/.
    bool unborn = false;
    // (each argv named first: GCC 16 crashes on a braced list inside a co_await's call)
    std::vector<std::string> stash{
        "git", "stash", "create", "lol: kept before a loss the user asked for"};
    auto made = co_await git(std::move(stash));
    if (!made && made.error().said.contains("initial commit")) {
        unborn = true;
        std::vector<std::string> ls{"git", "ls-files", "--cached"};
        auto listed = co_await git(std::move(ls));
        if (!listed) {
            co_return std::unexpected(cannot(listed.error().why));
        }
        if (listed->out.empty()) {
            co_return std::string(); // nothing staged, nothing tracked: nothing to keep
        }
        std::vector<std::string> write{"git", "write-tree"};
        auto tree = co_await git(std::move(write));
        if (!tree) {
            co_return std::unexpected(cannot(tree.error().why));
        }
        std::vector<std::string> commit{"git",
                                        "commit-tree",
                                        first_word(tree->out),
                                        "-m",
                                        "lol: index kept before a loss the user asked for"};
        made = co_await git(std::move(commit));
    }
    if (!made) {
        co_return std::unexpected(cannot(made.error().why));
    }
    auto sha = first_word(made->out);
    if (sha.empty()) {
        co_return std::string();
    }
    const auto ref = std::format("refs/lol/kept/{}",
                                 std::chrono::system_clock::now().time_since_epoch() /
                                     std::chrono::nanoseconds(1));
    std::vector<std::string> pin{"git", "update-ref", ref, sha};
    if (auto pinned = co_await git(std::move(pin)); !pinned) {
        co_return std::unexpected(cannot(pinned.error().why));
    }
    if (unborn) {
        co_return std::format("kept the user's staged files in commit {} ({}) first: `git "
                              "read-tree {}` brings the index back",
                              sha,
                              ref,
                              sha);
    }
    co_return std::format("kept the user's tracked files as staged and as edited in commit {} "
                          "({}) first: `git stash apply --index {}` brings both back",
                          sha,
                          ref,
                          sha);
}

} // namespace lol::tools
