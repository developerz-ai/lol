#include "fixture_repo.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <string_view>
#include <system_error>

#ifndef LOL_E2E_FIXTURES
#error "LOL_E2E_FIXTURES must name tests/e2e/fixtures (set by CMake)"
#endif
#ifndef LOL_E2E_REPOS
#error "LOL_E2E_REPOS must name the repos made by fixture_repos.cmake (set by CMake)"
#endif

namespace lol::e2e {

std::filesystem::path fixtures_dir() {
    return LOL_E2E_FIXTURES;
}

namespace {

// `heavy`: lol would queue the tests' commands in the real machine's ledger. `ulsp`: it would index
// the tests' repositories in the user's cache.
constexpr std::array<std::string_view, 2> kHidden{"heavy", "ulsp"};

bool has_hidden(const std::filesystem::path& dir) {
    return std::ranges::any_of(kHidden, [&dir](std::string_view program) {
        std::error_code ec;
        return std::filesystem::exists(dir / program, ec);
    });
}

} // namespace

std::string without_hidden(std::string_view path, const std::filesystem::path& links) {
    std::string out;
    for (const auto part : std::views::split(path, ':')) {
        std::filesystem::path dir{std::string_view{part}};
        if (has_hidden(dir)) {
            const auto rest = links / std::to_string(out.size());
            std::filesystem::create_directory(rest);
            for (const auto& entry : std::filesystem::directory_iterator{absolute(dir)}) {
                const auto name = entry.path().filename();
                if (!std::ranges::contains(kHidden, name.string())) {
                    std::filesystem::create_symlink(entry.path(), rest / name);
                }
            }
            dir = rest;
        }
        out += std::format("{}{}", out.empty() ? "" : ":", dir.string());
    }
    return out;
}

// The fixtures' own programs (a `gh` that is not logged in), then the developer's PATH.
std::string hermetic_path() {
    static const TempDir links{"path"};
    static const std::string path = [] {
        const char* set = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe): no Session is open
        return without_hidden(set != nullptr ? set : "/usr/bin:/bin", links.path());
    }();
    return std::format("{}:{}", (fixtures_dir() / "bin").string(), path);
}

std::vector<std::string> git_env(const std::filesystem::path& home) {
    return {
        std::format("PATH={}", hermetic_path()),
        std::format("HOME={}", home.string()),
        "GIT_CONFIG_NOSYSTEM=1",
        // No repository above the temp directory: it may lie in a checkout.
        std::format("GIT_CEILING_DIRECTORIES={}", home.parent_path().string()),
        std::format("GIT_CONFIG_GLOBAL={}", (home / ".gitconfig").string()),
        "GIT_AUTHOR_NAME=lol e2e",
        "GIT_AUTHOR_EMAIL=e2e@example.com",
        "GIT_COMMITTER_NAME=lol e2e",
        "GIT_COMMITTER_EMAIL=e2e@example.com",
        "GIT_TERMINAL_PROMPT=0",
        "LANG=C.UTF-8",
    };
}

FixtureRepo::FixtureRepo(TempDir dir) : dir_(std::move(dir)), root_(dir_.path() / "repo") {
}

std::expected<FixtureRepo, std::string> FixtureRepo::create(std::string_view name,
                                                            Options options) {
    const auto source = std::filesystem::path{LOL_E2E_REPOS} / name;
    if (!std::filesystem::is_directory(source)) {
        return std::unexpected(std::format("no fixture repo {}", source.string()));
    }
    FixtureRepo repo{TempDir{name}};
    std::error_code ec;
    std::filesystem::copy(source, repo.root_, std::filesystem::copy_options::recursive, ec);
    if (ec) {
        return std::unexpected(std::format("copy {}: {}", source.string(), ec.message()));
    }
    // The index knows the files of the build's copy: told of these, no git run compares contents.
    if (auto r = repo.git({"update-index", "-q", "--refresh"}); !r) {
        return std::unexpected(r.error());
    }
    if (options.with_origin) {
        const auto origin = repo.origin().string();
        if (auto r = repo.git({"init", "-q", "--bare", "-b", "main", origin}); !r) {
            return std::unexpected(r.error());
        }
        for (auto args : std::vector<std::vector<std::string>>{
                 {"remote", "add", "origin", origin},
                 {"push", "-q", "-u", "origin", "main"},
             }) {
            if (auto r = repo.git(std::move(args)); !r) {
                return std::unexpected(r.error());
            }
        }
    }
    return repo;
}

std::expected<std::string, std::string> FixtureRepo::git(std::vector<std::string> args) const {
    std::vector<std::string> argv{"git", "-C", root_.string()};
    argv.insert(
        argv.end(), std::make_move_iterator(args.begin()), std::make_move_iterator(args.end()));
    std::string command; // GCC 14 cannot std::format a vector
    for (const auto& a : argv) {
        command += command.empty() ? a : ' ' + a;
    }
    auto r = run_capture(std::move(argv), dir_.path(), git_env(dir_.path()));
    if (!r) {
        return std::unexpected(std::format("{}: {}", command, r.error()));
    }
    if (r->exit.code != 0) {
        return std::unexpected(std::format("{} exited {}: {}", command, r->exit.code, r->err));
    }
    return r->out;
}

std::expected<Captured, std::string> FixtureRepo::run(std::vector<std::string> argv) const {
    return run_capture(std::move(argv), root_, git_env(dir_.path()));
}

std::expected<std::string, std::string> FixtureRepo::read(std::string_view rel) const {
    std::ifstream in(root_ / rel, std::ios::binary);
    if (!in) {
        return std::unexpected(std::format("cannot read {}", (root_ / rel).string()));
    }
    return std::string(std::istreambuf_iterator<char>(in), {});
}

} // namespace lol::e2e
