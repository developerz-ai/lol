#include "lol/app/worktree.hpp"

#include "support/app_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <future>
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

TEST_CASE(
    "app: merged and squash-merged worktrees are suggested, not fresh, dirty or unmerged ones",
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

    const auto found = removable_worktrees(root, git.runner());
    REQUIRE(found.has_value());
    std::vector<std::filesystem::path> paths;
    for (const auto& w : *found) {
        paths.push_back(w.path);
    }
    std::ranges::sort(paths);
    CHECK(paths == std::vector<std::filesystem::path>{merged, squashed});

    // It only looks: everything is still there, the branches too.
    for (const auto& tree : {fresh, dirty, merged, gone, squashed}) {
        CHECK(std::filesystem::exists(tree));
    }
    const auto branches = git.git(root, {"branch", "--list", "lol/*"});
    for (const auto* name : {"fresh", "dirty", "merged", "gone", "squashed"}) {
        CHECK(branches.contains(std::string{"lol/"} + name));
    }
}

TEST_CASE("app: the suggested command shows what is unsaved now and removes nothing, odd paths too",
          "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto base = dir.path() / "it's a dir";
    std::filesystem::create_directories(base);
    const auto root = make_repo(git, base, true);
    auto wt = ensure_worktree(root, "done", git.runner());
    REQUIRE(wt.has_value());
    write_file(wt->path / "D", "d\n");
    git.git(wt->path, {"add", "D"});
    git.git(wt->path, {"commit", "-q", "-m", "d"});
    git.git(wt->path, {"push", "-q", "origin", "HEAD:main"});
    git.git(root, {"pull", "-q", "--ff-only", "origin", "main"});
    const auto found = removable_worktrees(root, git.runner());
    REQUIRE(found.has_value());
    REQUIRE(found->size() == 1);
    // Saved after the look: the command the user is given must show it, not delete it.
    write_file(root / ".git" / "info" / "exclude", ".env\n");
    write_file(wt->path / ".env", "MINE=1\n");
    const std::vector<std::string> argv{"sh", "-c", found->front().inspect};
    const auto ran = git.runner()(argv, dir.path());
    REQUIRE(ran.has_value());
    INFO(ran->err);
    CHECK(ran->exit == 0);
    CHECK(ran->out.contains(".env"));
    CHECK(slurp(wt->path / ".env") == "MINE=1\n");
    CHECK(git.git(root, {"branch", "--list", "lol/done"}).contains("lol/done"));
}

TEST_CASE("app: two `lol -w` starts for one new name share the checkout, set up once",
          "[app][concurrency]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```bash\n./setup.sh\n```\n");
    write_file(root / "setup.sh", "echo ran >> setups\n");
    std::filesystem::permissions(root / "setup.sh", std::filesystem::perms::owner_all);
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "setup"});

    GitRunner other_git{dir.path()};
    std::future<std::expected<Worktree, Error>> other;
    // The second start runs while the first has decided to create but has not yet: without a lock
    // it finishes in that gap, and the first one's `git worktree add` then fails.
    const RunCommand first = [&, run = git.runner()](std::span<const std::string> argv,
                                                     const std::filesystem::path& cwd) {
        if (!other.valid() && std::ranges::find(argv, "add") != argv.end()) {
            other = std::async(std::launch::async,
                               [&] { return ensure_worktree(root, "demo", other_git.runner()); });
            (void)other.wait_for(std::chrono::seconds{1});
        }
        return run(argv, cwd);
    };
    const auto a = ensure_worktree(root, "demo", first);
    REQUIRE(other.valid());
    const auto b = other.get();
    INFO((a ? std::string{} : a.error().message) << (b ? std::string{} : b.error().message));
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(a->created);
    CHECK_FALSE(b->created);
    CHECK(a->path == b->path);
    CHECK(slurp(a->path / "setups") == "ran\n");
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

TEST_CASE(
    "app: the look at merged worktrees is not fooled by tags named like the branch or the base",
    "[app]") {
    Landed r;
    const auto tree = r.worktree("demo");
    write_file(tree / "UNMERGED", "work\n");
    r.git.git(tree, {"add", "UNMERGED"});
    r.git.git(tree, {"commit", "-q", "-m", "unmerged"});
    r.git.git(r.root, {"tag", "lol/demo", "main"});                   // the branch, as if merged
    r.git.git(r.root, {"tag", "origin/main", "refs/heads/lol/demo"}); // the base, as if it had it
    const auto found = removable_worktrees(r.root, r.git.runner());
    REQUIRE(found.has_value());
    CHECK(found->empty());
    CHECK(std::filesystem::exists(tree / "UNMERGED"));
    CHECK(r.git.git(r.root, {"branch", "--list", "lol/demo"}).contains("lol/demo"));
}

TEST_CASE("app: a merged worktree whose ignored files are nowhere else is not suggested", "[app]") {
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

    const auto found = removable_worktrees(r.root, r.git.runner());
    REQUIRE(found.has_value());
    REQUIRE(found->size() == 1);
    CHECK(found->front().path == copied);
    CHECK(slurp(edited / ".env") == "KEY=1\nMINE=2\n");
    CHECK(std::filesystem::exists(data / "local.sqlite"));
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
