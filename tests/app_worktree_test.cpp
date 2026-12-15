#include "lol/app/worktree.hpp"

#include "support/app_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <iterator>

using namespace lol::app;
using lol::app::test::GitRunner;
using lol::app::test::make_repo;
using lol::app::test::TempDir;
using lol::app::test::write_file;

namespace {

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p);
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

TEST_CASE("app: worktree names that could escape or confuse git are refused", "[app]") {
    for (const auto* bad :
         {"",
          ".hidden",
          "-x",
          "a/b",
          "../up",
          "a..b",
          "x.lock",
          "sp ace",
          "0123456789012345678901234567890123456789012345678901234567890123456789"}) {
        INFO(bad);
        const auto r = check_worktree_name(bad);
        REQUIRE(!r.has_value());
        CHECK(r.error().exit == Exit::config);
    }
    CHECK(check_worktree_name("feat-1.2_x").has_value());
}

TEST_CASE("app: setup_command reads the Commands block of CLAUDE.md", "[app]") {
    CHECK_FALSE(setup_command("").has_value());
    CHECK_FALSE(setup_command("# x\n```\nbin/setup\n```\n").has_value()); // not a Commands section
    CHECK_FALSE(setup_command("## Commands\nbin/setup outside a fence\n").has_value());
    CHECK_FALSE(
        setup_command("## Commands\n```bash\nheavy bin/check   # the gate\n```\n").has_value());

    CHECK(
        setup_command("## Commands\n```bash\nbin/setup    # toolchain check\nbin/dev -v\n```\n") ==
        "bin/setup");
    CHECK(setup_command("## Commands\n```\nmake test\nmake setup\n```\n") == "make setup");
    CHECK(setup_command("## Commands\n```\nbun install   # install deps\n```\n") == "bun install");
    CHECK(setup_command("## Commands\n```\n./scripts/bootstrap.sh\n```\n") ==
          "./scripts/bootstrap.sh");
    // Only the Commands section counts; a later section with a setup line does not.
    CHECK_FALSE(
        setup_command("## Commands\n```\nmake\n```\n## Other\n```\nbin/setup\n```\n").has_value());
}

TEST_CASE("app: ensure_worktree outside a git repo fails with git's reason", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto r = ensure_worktree(dir.path(), "wt", git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().message.contains("git"));
}

TEST_CASE("app: ensure_worktree creates, hides, copies .env, runs setup, then reuses", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / ".gitignore", ".env*\n!.env.example\n");
    write_file(root / ".env", "TOKEN=x\n");
    write_file(root / ".env.local", "LOCAL=y\n");
    write_file(root / ".env.example", "TOKEN=\n");
    write_file(root / "CLAUDE.md", "## Commands\n```\n./setup.sh   # install deps\n```\n");
    write_file(root / "setup.sh", "#!/bin/sh\necho ran > .setup-ran\n");
    std::filesystem::permissions(
        root / "setup.sh", std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    git.git(root, {"add", ".gitignore", ".env.example", "CLAUDE.md", "setup.sh"});
    git.git(root, {"commit", "-q", "-m", "setup"});

    const auto wt = ensure_worktree(root, "wt1", git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(wt->created);
    CHECK(wt->path == root / ".claude" / "worktrees" / "wt1");
    CHECK(wt->branch == "lol/wt1");
    CHECK(git.git(wt->path, {"branch", "--show-current"}) == "lol/wt1\n");
    CHECK(slurp(wt->path / ".env") == "TOKEN=x\n");
    CHECK(slurp(wt->path / ".env.local") == "LOCAL=y\n");
    CHECK(wt->copied_env.size() == 2); // .env.example is tracked: git already put it there
    CHECK(wt->setup == "./setup.sh");
    CHECK(std::filesystem::exists(wt->path / ".setup-ran"));
    CHECK(git.git(root, {"status", "--porcelain"}).find(".claude") == std::string::npos);

    const auto again = ensure_worktree(root, "wt1", git.runner());
    REQUIRE(again.has_value());
    CHECK_FALSE(again->created);
    CHECK_FALSE(again->setup.has_value()); // setup runs once, at creation
    // The exclude line is written once, not per run.
    const auto common = git.git(root, {"rev-parse", "--path-format=absolute", "--git-common-dir"});
    const auto exclude =
        slurp(std::filesystem::path{common.substr(0, common.size() - 1)} / "info" / "exclude");
    CHECK(exclude.find(".claude/worktrees/") == exclude.rfind(".claude/worktrees/"));
}

TEST_CASE("app: a failing setup command is an error with the fix", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```\nbin/setup\n```\n");
    git.git(root, {"add", "CLAUDE.md"});
    git.git(root, {"commit", "-q", "-m", "c"});
    const auto r = ensure_worktree(root, "wt", git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().message.contains("bin/setup"));
    CHECK(r.error().fix.contains("bin/setup"));
}

TEST_CASE("app: a dir in the worktree slot that is not a worktree is refused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    std::filesystem::create_directories(root / ".claude" / "worktrees" / "junk");
    const auto r = ensure_worktree(root, "junk", git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().exit == Exit::config);
}

TEST_CASE("app: prune keeps fresh and dirty worktrees, removes merged and gone ones", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), true);
    const auto make = [&](const char* name) {
        auto wt = ensure_worktree(root, name, git.runner());
        REQUIRE(wt.has_value());
        return wt->path;
    };
    const auto fresh = make("fresh");
    const auto dirty = make("dirty");
    const auto merged = make("merged");
    const auto gone = make("gone");

    write_file(dirty / "WIP", "x\n");
    // merged: a commit that lands on origin/main.
    write_file(merged / "M", "m\n");
    git.git(merged, {"add", "M"});
    git.git(merged, {"commit", "-q", "-m", "m"});
    git.git(merged, {"push", "-q", "origin", "lol/merged:main"});
    // gone: pushed with an upstream, then deleted on the remote (a squash merge + delete).
    write_file(gone / "G", "g\n");
    git.git(gone, {"add", "G"});
    git.git(gone, {"commit", "-q", "-m", "g"});
    git.git(gone, {"push", "-q", "-u", "origin", "lol/gone"});
    git.git(root, {"push", "-q", "origin", "--delete", "lol/gone"});

    const auto removed = prune_merged_worktrees(root, git.runner());
    REQUIRE(removed.has_value());
    CHECK(removed->removed.size() == 2);
    CHECK(removed->warnings.empty());
    CHECK(std::filesystem::exists(fresh));
    CHECK(std::filesystem::exists(dirty));
    CHECK_FALSE(std::filesystem::exists(merged));
    CHECK_FALSE(std::filesystem::exists(gone));
    const auto branches = git.git(root, {"branch", "--list", "lol/*"});
    CHECK_FALSE(branches.contains("lol/merged"));
    CHECK_FALSE(branches.contains("lol/gone"));
    CHECK(branches.contains("lol/fresh"));
}

TEST_CASE("app: lol state is excluded from git only inside a repo", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto plain = dir.path() / "plain";
    std::filesystem::create_directories(plain);
    const auto outside = exclude_lol_state(plain, git.runner());
    REQUIRE(outside.has_value());
    CHECK_FALSE(*outside);
    CHECK_FALSE(std::filesystem::exists(plain / ".git"));
}

TEST_CASE("app: first use adds tmp/lol/ and .claude/worktrees/ to info/exclude, once", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto exclude = root / ".git" / "info" / "exclude";
    write_file(exclude, "# mine\n*.log"); // no trailing newline: kept, then extended
    const auto first = exclude_lol_state(root, git.runner());
    REQUIRE(first.has_value());
    CHECK(*first);
    CHECK(slurp(exclude) == "# mine\n*.log\ntmp/lol/\n.claude/worktrees/\n");

    const auto second = exclude_lol_state(root, git.runner());
    REQUIRE(second.has_value());
    CHECK_FALSE(*second);
    CHECK(slurp(exclude) == "# mine\n*.log\ntmp/lol/\n.claude/worktrees/\n");

    // A line that already covers one entry (leading slash, no trailing slash) counts.
    write_file(exclude, "/tmp/lol\n");
    REQUIRE(exclude_lol_state(root, git.runner()).value());
    CHECK(slurp(exclude) == "/tmp/lol\n.claude/worktrees/\n");

    std::filesystem::create_directories(root / "tmp" / "lol");
    write_file(root / "tmp" / "lol" / "spill.txt", "x");
    std::filesystem::create_directories(root / ".claude" / "worktrees" / "w");
    write_file(root / ".claude" / "worktrees" / "w" / "f", "x");
    CHECK(git.git(root, {"status", "--porcelain"}).empty());
}
