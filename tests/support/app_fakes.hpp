#pragma once

// Test doubles for src/lol/app: a temp git repo and a recording command runner.

#include "lol/app/command.hpp"

#include "support/temp_dir.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace lol::app::test {

using TempDir = lol::test::TempDir;

inline void write_file(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
    if (!out) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

// Runs git for real, in a sealed config (no global/system config, fixed identity, no inherited
// repository overrides), recording
// every argv. Git is local and fast: no network, no fake needed for its semantics.
class GitRunner {
public:
    explicit GitRunner(std::filesystem::path home) : home_(std::move(home)) {}

    [[nodiscard]] RunCommand runner() {
        return [this](std::span<const std::string> argv, const std::filesystem::path& cwd) {
            calls.emplace_back(argv.begin(), argv.end());
            // An outer git (a hook, a developer's GIT_DIR) must not redirect the fixture's git
            // to another repository or index.
            std::vector<std::string> wrapped{"env",
                                             "-u",
                                             "GIT_DIR",
                                             "-u",
                                             "GIT_WORK_TREE",
                                             "-u",
                                             "GIT_INDEX_FILE",
                                             "-u",
                                             "GIT_OBJECT_DIRECTORY",
                                             "-u",
                                             "GIT_ALTERNATE_OBJECT_DIRECTORIES",
                                             "-u",
                                             "GIT_COMMON_DIR",
                                             "-u",
                                             "GIT_NAMESPACE",
                                             "-u",
                                             "GIT_PREFIX",
                                             "GIT_CONFIG_NOSYSTEM=1",
                                             "GIT_CONFIG_GLOBAL=" + (home_ / ".gitconfig").string(),
                                             "GIT_AUTHOR_NAME=t",
                                             "GIT_AUTHOR_EMAIL=t@example.com",
                                             "GIT_COMMITTER_NAME=t",
                                             "GIT_COMMITTER_EMAIL=t@example.com"};
            wrapped.insert(wrapped.end(), argv.begin(), argv.end());
            return run_command(wrapped, cwd);
        };
    }

    // Runs one git command that must succeed; returns stdout.
    std::string git(const std::filesystem::path& dir, std::vector<std::string> args) {
        args.insert(args.begin(), {"git", "-C", dir.string()});
        auto r = runner()(args, dir);
        if (!r || r->exit != 0) {
            std::string cmd; // GCC 14 cannot std::format a vector
            for (const auto& a : args) {
                cmd += a + ' ';
            }
            throw std::runtime_error(std::format("{}failed: {}", cmd, r ? r->err : r.error()));
        }
        return r->out;
    }

    std::vector<std::vector<std::string>> calls;

private:
    std::filesystem::path home_;
};

// A repo with one commit on main at <dir>/repo, optionally with a bare origin at <dir>/origin.git.
inline std::filesystem::path
make_repo(GitRunner& git, const std::filesystem::path& dir, bool origin) {
    const auto root = dir / "repo";
    std::filesystem::create_directories(root);
    git.git(root, {"init", "-q", "-b", "main"});
    write_file(root / "README.md", "# fixture\n");
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "init"});
    if (origin) {
        git.git(dir, {"init", "-q", "--bare", "-b", "main", (dir / "origin.git").string()});
        git.git(root, {"remote", "add", "origin", (dir / "origin.git").string()});
        git.git(root, {"push", "-q", "-u", "origin", "main"});
    }
    return root;
}

} // namespace lol::app::test
