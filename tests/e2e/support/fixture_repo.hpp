#pragma once

#include "child.hpp"
#include "temp_dir.hpp"

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace lol::e2e {

// A throwaway git repo: a copy of the one the build made from tests/e2e/fixtures/<name>/, committed
// on `main`, with an optional bare `origin` next to it (pushed), all inside one TempDir removed on
// destruction.
class FixtureRepo {
public:
    struct Options {
        bool with_origin = false; // a bare remote, for worktree-merge and PR-less push flows
    };

    [[nodiscard]] static std::expected<FixtureRepo, std::string> create(std::string_view name,
                                                                        Options options);

    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

    [[nodiscard]] std::filesystem::path origin() const { return dir_.path() / "origin.git"; }

    // Runs `git -C root args...` with a fixed identity; the output on success.
    [[nodiscard]] std::expected<std::string, std::string> git(std::vector<std::string> args) const;

    // Runs a command in the repo (e.g. the fixture's own test); the full result.
    [[nodiscard]] std::expected<Captured, std::string> run(std::vector<std::string> argv) const;

    [[nodiscard]] std::expected<std::string, std::string> read(std::string_view rel) const;

private:
    explicit FixtureRepo(TempDir dir);

    TempDir dir_;
    std::filesystem::path root_;
};

// The environment for git and fixture commands: PATH (fixtures/bin first) and a fixed identity,
// nothing else from the developer's box (no global git config, no hooks).
[[nodiscard]] std::vector<std::string> git_env(const std::filesystem::path& home);

// The PATH in git_env().
[[nodiscard]] std::string hermetic_path();

// `path` without the `heavy` and the `ulsp` of this machine: a directory that holds one is replaced
// by one in `links`, which lives as long as the path is used, with a link to everything else in it.
[[nodiscard]] std::string without_hidden(std::string_view path, const std::filesystem::path& links);

// tests/e2e/fixtures, from the LOL_E2E_FIXTURES compile definition.
[[nodiscard]] std::filesystem::path fixtures_dir();

} // namespace lol::e2e
