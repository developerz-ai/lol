#include "lol/app/worktree.hpp"

#include "support/app_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>
#include <fstream>
#include <functional>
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
        "bin/setup    # toolchain check");
    CHECK(setup_command("## Commands\n```\nmake test\nmake setup\n```\n") == "make setup");
    CHECK(setup_command("## Commands\n```\nbun install   # install deps\n```\n") ==
          "bun install   # install deps");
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
    CHECK(wt->setup == "./setup.sh   # install deps");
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

TEST_CASE("app: a .env ignored only by an uncommitted .gitignore stays ignored in the worktree",
          "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / ".gitignore", ".env\n"); // never committed: the worktree has no copy of it
    write_file(root / ".env", "TOKEN=x\n");

    const auto wt = ensure_worktree(root, "wt", git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    REQUIRE(wt->copied_env.size() == 1);
    CHECK(slurp(wt->path / ".env") == "TOKEN=x\n");
    // git add -A in the worktree must not stage the secret.
    CHECK_FALSE(
        git.git(wt->path, {"status", "--porcelain", "--untracked-files=all"}).contains(".env"));
    git.git(wt->path, {"check-ignore", "-q", "--", ".env"});
}

TEST_CASE("app: a .env the worktree deliberately un-ignores is not copied", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / ".gitignore", "!.env.shared\n");
    git.git(root, {"add", ".gitignore"});
    git.git(root, {"commit", "-q", "-m", "c"});
    write_file(root / ".gitignore", ".env.shared\n"); // ignored in this checkout only (uncommitted)
    write_file(root / ".env.shared", "S=1\n");

    const auto wt = ensure_worktree(root, "wt", git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(wt->copied_env.empty());
    CHECK_FALSE(std::filesystem::exists(wt->path / ".env.shared"));
}

TEST_CASE("app: a worktree switched off its lol/<name> branch is not reused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto wt = ensure_worktree(root, "demo", git.runner());
    REQUIRE(wt.has_value());
    git.git(wt->path, {"switch", "-q", "-c", "other"});

    const auto again = ensure_worktree(root, "demo", git.runner());
    REQUIRE(!again.has_value());
    CHECK(again.error().exit == Exit::config);
    CHECK(again.error().message.contains("other"));
    CHECK(again.error().fix.contains("lol/demo"));
}

TEST_CASE("app: a separate repository in the worktree slot is not reused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto slot = root / ".claude" / "worktrees" / "alien";
    std::filesystem::create_directories(slot);
    git.git(slot, {"init", "-q", "-b", "lol/alien"});
    write_file(slot / "f", "x\n");
    git.git(slot, {"add", "f"});
    git.git(slot, {"commit", "-q", "-m", "alien"});

    const auto r = ensure_worktree(root, "alien", git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().exit == Exit::config);
}

TEST_CASE("app: a setup that failed runs again when the worktree is reused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto flag = dir.path() / "deps-reachable";
    write_file(root / "CLAUDE.md", "## Commands\n```\n./setup.sh   # install deps\n```\n");
    write_file(
        root / "setup.sh",
        std::format("#!/bin/sh\ntest -f '{}' || exit 1\necho ran > .setup-ran\n", flag.string()));
    std::filesystem::permissions(
        root / "setup.sh", std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    git.git(root, {"add", "CLAUDE.md", "setup.sh"});
    git.git(root, {"commit", "-q", "-m", "setup"});

    const auto failed = ensure_worktree(root, "wt", git.runner());
    REQUIRE(!failed.has_value());
    CHECK(failed.error().message.contains("./setup.sh"));

    write_file(flag, "");
    const auto retried = ensure_worktree(root, "wt", git.runner());
    INFO((retried ? std::string{} : retried.error().message));
    REQUIRE(retried.has_value());
    CHECK_FALSE(retried->created);
    CHECK(retried->setup == "./setup.sh   # install deps");
    CHECK(std::filesystem::exists(retried->path / ".setup-ran"));
    // The setup marker lives in git's own dir: the status shows only what the script wrote.
    CHECK(git.git(retried->path, {"status", "--porcelain"}) == "?? .setup-ran\n");

    const auto done = ensure_worktree(root, "wt", git.runner());
    REQUIRE(done.has_value());
    CHECK_FALSE(done->setup.has_value()); // succeeded once: not run again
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

TEST_CASE("app: prune removes merged and squash-merged worktrees, keeps fresh, dirty and "
          "unmerged ones",
          "[app]") {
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
    const auto squashed = make("squashed");

    write_file(dirty / "WIP", "x\n");
    // merged: a commit that lands on origin/main.
    write_file(merged / "M", "m\n");
    git.git(merged, {"add", "M"});
    git.git(merged, {"commit", "-q", "-m", "m"});
    git.git(merged, {"push", "-q", "origin", "lol/merged:main"});
    // gone: pushed with an upstream, then deleted on the remote WITHOUT a merge. A gone upstream
    // is no evidence: lol/gone is the only ref that still holds commit G.
    write_file(gone / "G", "g\n");
    git.git(gone, {"add", "G"});
    git.git(gone, {"commit", "-q", "-m", "g"});
    git.git(gone, {"push", "-q", "-u", "origin", "lol/gone"});
    git.git(root, {"push", "-q", "origin", "--delete", "lol/gone"});
    // squashed: its change lands on origin/main as a different commit (a squash merge), then
    // the remote branch is deleted.
    write_file(squashed / "S", "s\n");
    git.git(squashed, {"add", "S"});
    git.git(squashed, {"commit", "-q", "-m", "s"});
    git.git(squashed, {"push", "-q", "-u", "origin", "lol/squashed"});
    git.git(root, {"pull", "-q", "--ff-only", "origin", "main"});
    write_file(root / "S", "s\n");
    git.git(root, {"add", "S"});
    git.git(root, {"commit", "-q", "-m", "squash of lol/squashed"});
    git.git(root, {"push", "-q", "origin", "main"});
    git.git(root, {"push", "-q", "origin", "--delete", "lol/squashed"});

    const auto removed = prune_merged_worktrees(root, git.runner());
    REQUIRE(removed.has_value());
    CHECK(removed->removed.size() == 2);
    CHECK(removed->warnings.empty());
    CHECK(std::filesystem::exists(fresh));
    CHECK(std::filesystem::exists(dirty));
    CHECK(std::filesystem::exists(gone));
    CHECK_FALSE(std::filesystem::exists(merged));
    CHECK_FALSE(std::filesystem::exists(squashed));
    const auto branches = git.git(root, {"branch", "--list", "lol/*"});
    CHECK_FALSE(branches.contains("lol/merged"));
    CHECK_FALSE(branches.contains("lol/squashed"));
    CHECK(branches.contains("lol/gone"));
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

namespace {

// A repo with an origin and a worktree `name` whose one commit landed on origin/main.
struct Landed {
    TempDir dir;
    GitRunner git{dir.path()};
    std::filesystem::path root = make_repo(git, dir.path(), true);

    std::filesystem::path worktree(const std::string& name) {
        auto wt = ensure_worktree(root, name, git.runner());
        REQUIRE(wt.has_value());
        write_file(wt->path / name, "x\n");
        git.git(wt->path, {"add", name});
        git.git(wt->path, {"commit", "-q", "-m", name});
        git.git(wt->path, {"push", "-q", "origin", "HEAD:main"});
        git.git(root, {"pull", "-q", "--ff-only", "origin", "main"});
        return wt->path;
    }
};

} // namespace

TEST_CASE("app: prune is not fooled by tags named like the branch or the base", "[app]") {
    Landed r;
    const auto tree = r.worktree("demo");
    write_file(tree / "UNMERGED", "work\n");
    r.git.git(tree, {"add", "UNMERGED"});
    r.git.git(tree, {"commit", "-q", "-m", "unmerged"});
    r.git.git(r.root, {"tag", "lol/demo", "main"});                   // the branch, as if merged
    r.git.git(r.root, {"tag", "origin/main", "refs/heads/lol/demo"}); // the base, as if it had it
    const auto pruned = prune_merged_worktrees(r.root, r.git.runner());
    REQUIRE(pruned.has_value());
    CHECK(pruned->removed.empty());
    CHECK(std::filesystem::exists(tree / "UNMERGED"));
    CHECK(r.git.git(r.root, {"branch", "--list", "lol/demo"}).contains("lol/demo"));
}

TEST_CASE("app: prune keeps a merged worktree whose ignored files are nowhere else", "[app]") {
    Landed r;
    write_file(r.root / ".git" / "info" / "exclude", ".env\n*.sqlite\nnode_modules/\n");
    write_file(r.root / ".env", "KEY=1\n");
    const auto edited = r.worktree("edited");
    const auto data = r.worktree("data");
    const auto copied = r.worktree("copied");
    write_file(edited / ".env", "KEY=1\nMINE=2\n"); // the only copy of MINE
    write_file(data / "local.sqlite", "rows");
    write_file(copied / "node_modules" / "dep" / "index.js", "x"); // reinstalled any time
    write_file(copied / "tmp" / "lol" / "log", "x");               // lol's own scratch
    REQUIRE(slurp(copied / ".env") == "KEY=1\n");

    const auto pruned = prune_merged_worktrees(r.root, r.git.runner());
    REQUIRE(pruned.has_value());
    CHECK(pruned->removed == std::vector<std::filesystem::path>{copied});
    CHECK(slurp(edited / ".env") == "KEY=1\nMINE=2\n");
    CHECK(std::filesystem::exists(data / "local.sqlite"));
}

namespace {

// Runs `then` right before the first git command whose argv holds `word`.
lol::app::RunCommand before(GitRunner& git, std::string word, std::function<void()> then) {
    return [real = git.runner(), word = std::move(word), then = std::move(then), done = false](
               std::span<const std::string> argv, const std::filesystem::path& cwd) mutable {
        if (!done && std::ranges::find(argv, word) != argv.end()) {
            done = true;
            then();
        }
        return real(argv, cwd);
    };
}

} // namespace

TEST_CASE("app: prune keeps a worktree that got a commit after the first check", "[app]") {
    Landed r;
    const auto tree = r.worktree("late");
    const auto pruned = prune_merged_worktrees(r.root, before(r.git, "move", [&] {
                                                   write_file(tree / "LATE", "late\n");
                                                   r.git.git(tree, {"add", "LATE"});
                                                   r.git.git(tree, {"commit", "-q", "-m", "late"});
                                               }));
    REQUIRE(pruned.has_value());
    CHECK(pruned->removed.empty());
    CHECK(slurp(tree / "LATE") == "late\n");
    CHECK(r.git.git(tree, {"log", "-1", "--format=%s"}) == "late\n");
}

TEST_CASE("app: prune deletes a branch only at the commit it checked, checked out nowhere",
          "[app]") {
    Landed r;
    const auto tree = r.worktree("late");
    const auto tip = r.git.git(r.root, {"rev-parse", "refs/heads/lol/late"});
    SECTION("the ref moved") {
        const auto pruned =
            prune_merged_worktrees(r.root, before(r.git, "update-ref", [&] {
                                       r.git.git(r.root, {"branch", "-f", "lol/late", "main~1"});
                                   }));
        REQUIRE(pruned.has_value());
        CHECK(pruned->removed.size() == 1);
        CHECK(pruned->warnings.size() == 1);
    }
    SECTION("another checkout took it") {
        const auto other = (r.dir.path() / "other").string();
        // After the removal, the first command is the list that looks for checkouts.
        int lists = 0;
        const auto real = r.git.runner();
        const auto pruned = prune_merged_worktrees(
            r.root, [&](std::span<const std::string> argv, const std::filesystem::path& cwd) {
                if (std::ranges::find(argv, "list") != argv.end() && ++lists == 2) {
                    r.git.git(r.root, {"worktree", "add", "-q", other, "lol/late"});
                }
                return real(argv, cwd);
            });
        REQUIRE(pruned.has_value());
        CHECK(pruned->removed.size() == 1);
        CHECK(r.git.git(r.root, {"rev-parse", "refs/heads/lol/late"}) == tip);
    }
    CHECK_FALSE(std::filesystem::exists(tree));
    CHECK(r.git.git(r.root, {"branch", "--list", "lol/late"}).contains("lol/late"));
}

TEST_CASE("app: prune never deletes an ignored file saved after its checks", "[app]") {
    Landed r;
    write_file(r.root / ".git" / "info" / "exclude", ".env\n");
    write_file(r.root / ".env", "KEY=1\n");
    const auto tree = r.worktree("late");
    REQUIRE(slurp(tree / ".env") == "KEY=1\n"); // the same as in the main checkout
    const auto save = [&] { write_file(tree / ".env", "KEY=1\nMINE=2\n"); };
    const std::string when = GENERATE("move", "remove");
    INFO("saved before git worktree " << when);
    const auto pruned = prune_merged_worktrees(r.root, before(r.git, when, save));
    REQUIRE(pruned.has_value());
    CHECK(slurp(tree / ".env") == "KEY=1\nMINE=2\n");
}

TEST_CASE("app: a checkout an interrupted prune moved aside comes back", "[app]") {
    Landed r;
    const auto tree = r.worktree("half");
    const auto aside = tree.parent_path() / ".prune-half";
    r.git.git(r.root, {"worktree", "move", tree.string(), aside.string()});
    const auto pruned = prune_merged_worktrees(r.root, r.git.runner());
    REQUIRE(pruned.has_value());
    CHECK(pruned->warnings.empty());
    CHECK(std::filesystem::exists(tree / "half"));
    CHECK_FALSE(std::filesystem::exists(aside));
}

TEST_CASE("app: a setup line keeps its quoted arguments", "[app]") {
    const auto command =
        setup_command("## Commands\n```bash\n./setup.sh \"build #2\"   # deps\n```\n");
    REQUIRE(command.has_value());
    const TempDir dir;
    write_file(dir.path() / "setup.sh", "printf '%s|%s' \"$#\" \"$1\"\n");
    std::filesystem::permissions(dir.path() / "setup.sh", std::filesystem::perms::owner_all);
    const std::vector<std::string> argv{"sh", "-c", command.value_or("")};
    const auto ran = run_command(argv, dir.path());
    REQUIRE(ran.has_value());
    CHECK(ran->out == "1|build #2");
}
