#include "lol/config/project.hpp"

#include "support/config_fakes.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

using lol::config::test::FakeEnv;
using lol::test::TempDir;
namespace fs = std::filesystem;

TEST_CASE("project: outside a repository is an error", "[config][project]") {
    const TempDir dir;
    const auto root = lol::config::repo_root(dir.path());
    REQUIRE_FALSE(root.has_value());
    CHECK(root.error().code == lol::config::Code::not_a_repo);
}

TEST_CASE("project: the root is the nearest dir with .git, dir or file", "[config][project]") {
    const TempDir dir;
    fs::create_directories(dir.path() / "repo" / ".git");
    fs::create_directories(dir.path() / "repo" / "src" / "deep");
    CHECK(lol::config::repo_root(dir.path() / "repo" / "src" / "deep").value() ==
          dir.path() / "repo");

    // A worktree has a .git file.
    fs::create_directories(dir.path() / "repo" / "wt");
    std::ofstream{dir.path() / "repo" / "wt" / ".git"} << "gitdir: ../.git/worktrees/wt\n";
    CHECK(lol::config::repo_root(dir.path() / "repo" / "wt").value() == dir.path() / "repo" / "wt");
    CHECK(lol::config::mcp_json(dir.path() / "repo") == dir.path() / "repo" / ".mcp.json");
}

TEST_CASE("project: scratch is tmp/lol when tmp/ exists, else the cache", "[config][project]") {
    const TempDir dir;
    const auto root = dir.path() / "repo";
    fs::create_directories(root);

    const FakeEnv empty;
    CHECK_FALSE(lol::config::scratch_dir(root, empty.lookup()).has_value());

    FakeEnv home;
    home.set("HOME", (dir.path() / "home").string());
    const auto hash = lol::config::path_hash(root);
    CHECK(hash.size() == 16);
    CHECK(lol::config::scratch_dir(root, home.lookup()).value() ==
          dir.path() / "home" / ".cache" / "lol" / hash);

    FakeEnv xdg;
    xdg.set("XDG_CACHE_HOME", (dir.path() / "cache").string());
    CHECK(lol::config::scratch_dir(root, xdg.lookup()).value() ==
          dir.path() / "cache" / "lol" / hash);

    fs::create_directories(root / "tmp");
    CHECK(lol::config::scratch_dir(root, home.lookup()).value() == root / "tmp" / "lol");
    // Nothing was created by asking.
    CHECK_FALSE(fs::exists(root / "tmp" / "lol"));
    CHECK_FALSE(fs::exists(dir.path() / "home"));
}

TEST_CASE("project: the hash is stable and differs per path", "[config][project]") {
    CHECK(lol::config::path_hash("/a/repo") == lol::config::path_hash("/a/repo"));
    CHECK(lol::config::path_hash("/a/repo") != lol::config::path_hash("/b/repo"));
}
