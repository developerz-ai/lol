#include "lol/app/worktree.hpp"

#include "support/app_fakes.hpp"
#include "support/tools_fakes.hpp"
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <thread>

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

namespace {

std::string line_of(std::string_view claude_md) {
    return setup_command(claude_md).value_or(SetupCommand{}).line;
}

} // namespace

TEST_CASE("app: setup_command reads the Commands block of CLAUDE.md", "[app]") {
    CHECK_FALSE(setup_command("").has_value());
    CHECK_FALSE(setup_command("# x\n```\nbin/setup\n```\n").has_value()); // not a Commands section
    CHECK_FALSE(setup_command("## Commands\nbin/setup outside a fence\n").has_value());
    CHECK_FALSE(
        setup_command("## Commands\n```bash\nheavy bin/check   # the gate\n```\n").has_value());

    CHECK(line_of("## Commands\n```bash\nbin/setup    # toolchain check\nbin/dev -v\n```\n") ==
          "bin/setup    # toolchain check");
    CHECK(line_of("## Commands\n```\nmake test\nmake setup\n```\n") == "make setup");
    CHECK(line_of("## Commands\n```\nbun install   # install deps\n```\n") ==
          "bun install   # install deps");
    CHECK(line_of("## Commands\n```\n./scripts/bootstrap.sh\n```\n") == "./scripts/bootstrap.sh");
    // A comment that only mentions setup further in says nothing about its own line.
    CHECK(line_of("## Commands\n```\nbin/rails db:reset   # wipes the db; run setup after\n"
                  "bin/setup   # Setup: deps and the db\n```\n") ==
          "bin/setup   # Setup: deps and the db");
    CHECK_FALSE(setup_command("## Commands\n```\nmake db   # the db, needs bootstrap first\n```\n")
                    .has_value());
    // Only the Commands section counts; a later section with a setup line does not.
    CHECK_FALSE(
        setup_command("## Commands\n```\nmake\n```\n## Other\n```\nbin/setup\n```\n").has_value());
}

TEST_CASE("app: ensure_worktree outside a git repo fails with git's reason", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto r = ensure_worktree(dir.path(), "wt", git.runner(), git.runner());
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

    const auto wt = ensure_worktree(root, "wt1", git.runner(), git.runner());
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

    const auto again = ensure_worktree(root, "wt1", git.runner(), git.runner());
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
    const auto r = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().message.contains("bin/setup"));
    CHECK(r.error().fix.contains("bin/setup"));
}

TEST_CASE("app: the setup runs on its own runner, never under git's short limit", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```\n./setup.sh   # install deps\n```\n");
    write_file(root / "setup.sh", "#!/bin/sh\necho ran > .setup-ran\n");
    std::filesystem::permissions(
        root / "setup.sh", std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "setup"});
    // Failure first: git's runner refuses the setup, as a 2-minute limit kills a long install.
    const auto inner = git.runner();
    const RunCommand git_only = [&](std::span<const std::string> argv,
                                    const std::filesystem::path& cwd) {
        if (argv.front() != "git") {
            return std::expected<CommandResult, std::string>(
                std::unexpected("timed out after 2 min"));
        }
        return inner(argv, cwd);
    };
    std::vector<std::string> setups;
    const RunCommand setup = [&](std::span<const std::string> argv,
                                 const std::filesystem::path& cwd) {
        setups.push_back(argv.back());
        return inner(argv, cwd);
    };
    const auto wt = ensure_worktree(root, "wt", git_only, setup);
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(setups == std::vector<std::string>{"./setup.sh   # install deps"});
    CHECK(std::filesystem::exists(wt->path / ".setup-ran"));
}

TEST_CASE("app: a .env ignored only by an uncommitted .gitignore stays ignored in the worktree",
          "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / ".gitignore", ".env\n"); // never committed: the worktree has no copy of it
    write_file(root / ".env", "TOKEN=x\n");

    const auto wt = ensure_worktree(root, "wt", git.runner(), git.runner());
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

    const auto wt = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(wt->copied_env.empty());
    CHECK_FALSE(std::filesystem::exists(wt->path / ".env.shared"));
}

TEST_CASE("app: a worktree switched off its lol/<name> branch is not reused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto base = dir.path() / "a b; exit 3";
    std::filesystem::create_directories(base);
    const auto root = make_repo(git, base, false);
    const auto wt = ensure_worktree(root, "demo", git.runner(), git.runner());
    REQUIRE(wt.has_value());
    git.git(wt->path, {"switch", "-q", "-c", "other"});

    const auto again = ensure_worktree(root, "demo", git.runner(), git.runner());
    REQUIRE(!again.has_value());
    CHECK(again.error().exit == Exit::config);
    CHECK(again.error().message.contains("other"));
    // The fix is for pasting into a shell: it works whatever the path holds.
    const std::vector<std::string> fix{"sh", "-c", again.error().fix};
    const auto fixed = git.runner()(fix, dir.path());
    REQUIRE(fixed.has_value());
    INFO(again.error().fix << "\n" << fixed->err);
    CHECK(fixed->exit == 0);
    CHECK(ensure_worktree(root, "demo", git.runner(), git.runner()).has_value());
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

    const auto r = ensure_worktree(root, "alien", git.runner(), git.runner());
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

    const auto failed = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(!failed.has_value());
    CHECK(failed.error().message.contains("./setup.sh"));

    write_file(flag, "");
    const auto retried = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((retried ? std::string{} : retried.error().message));
    REQUIRE(retried.has_value());
    CHECK_FALSE(retried->created);
    CHECK(retried->setup == "./setup.sh   # install deps");
    CHECK(std::filesystem::exists(retried->path / ".setup-ran"));
    // The setup marker lives in git's own dir: the status shows only what the script wrote.
    CHECK(git.git(retried->path, {"status", "--porcelain"}) == "?? .setup-ran\n");

    const auto done = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(done.has_value());
    CHECK_FALSE(done->setup.has_value()); // succeeded once: not run again
}

TEST_CASE("app: a dir in the worktree slot that is not a worktree is refused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    std::filesystem::create_directories(root / ".claude" / "worktrees" / "junk");
    const auto r = ensure_worktree(root, "junk", git.runner(), git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().exit == Exit::config);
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
            other = std::async(std::launch::async, [&] {
                return ensure_worktree(root, "demo", other_git.runner(), other_git.runner());
            });
            (void)other.wait_for(std::chrono::seconds{1});
        }
        return run(argv, cwd);
    };
    const auto a = ensure_worktree(root, "demo", first, first);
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

TEST_CASE("app: a repo that holds lol's own state dir ($HOME as dotfiles) never stages it",
          "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const lol::test::ScopedEnv home{{"HOME", root.c_str()}};
    REQUIRE(exclude_lol_state(root, git.runner()).value());
    CHECK(slurp(root / ".git" / "info" / "exclude").contains("/.lol/\n"));
    write_file(root / ".lol" / "lol.db", "db");
    write_file(root / ".lol" / "lol.db-wal", "wal");
    write_file(root / ".lol" / "logs" / "lol.log", "log");
    CHECK(git.git(root, {"status", "--porcelain"}).empty());
    CHECK_FALSE(exclude_lol_state(root, git.runner()).value()); // once
}

TEST_CASE("app: a state dir whose path has ignore metacharacters is hidden literally", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto home = root / "profile[1]" / "#x *";
    std::filesystem::create_directories(home);
    const lol::test::ScopedEnv env{{"HOME", home.c_str()}};
    REQUIRE(exclude_lol_state(root, git.runner()).value());
    write_file(home / ".lol" / "lol.db", "db");
    write_file(root / "profile1" / "#x a" / ".lol" / "keep", "not lol's"); // the glob's other match
    const auto status = git.git(root, {"status", "--porcelain", "--untracked-files=all"});
    CHECK(status.contains("profile1/"));
    CHECK_FALSE(status.contains("profile[1]"));
    CHECK_FALSE(exclude_lol_state(root, git.runner()).value()); // once
}

TEST_CASE("app: lol state is excluded where GIT_COMMON_DIR or GIT_DIR points git", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto elsewhere = dir.path() / "elsewhere";
    std::filesystem::copy(root / ".git", elsewhere, std::filesystem::copy_options::recursive);
    const auto before = slurp(root / ".git" / "info" / "exclude");
    for (const auto* variable : {"GIT_COMMON_DIR", "GIT_DIR"}) {
        INFO(variable);
        write_file(elsewhere / "info" / "exclude", "");
        const lol::test::ScopedEnv env{{variable, elsewhere.c_str()}};
        // The fixture's git drops inherited GIT_* variables; this one keeps them, as lol does.
        const auto hidden = exclude_lol_state(
            root, [](std::span<const std::string> argv, const std::filesystem::path& cwd) {
                return run_command(argv, cwd);
            });
        REQUIRE(hidden.has_value());
        CHECK(*hidden);
        CHECK(slurp(elsewhere / "info" / "exclude") == "tmp/lol/\n.claude/worktrees/\n");
        CHECK(slurp(root / ".git" / "info" / "exclude") == before);
    }
}

TEST_CASE("app: a setup line keeps its quoted arguments", "[app]") {
    const auto command =
        setup_command("## Commands\n```bash\n./setup.sh \"build #2\"   # deps\n```\n");
    REQUIRE(command.has_value());
    const TempDir dir;
    write_file(dir.path() / "setup.sh", "printf '%s|%s' \"$#\" \"$1\"\n");
    std::filesystem::permissions(dir.path() / "setup.sh", std::filesystem::perms::owner_all);
    const std::vector<std::string> argv{"sh", "-c", command.value_or(SetupCommand{}).line};
    const auto ran = run_command(argv, dir.path());
    REQUIRE(ran.has_value());
    CHECK(ran->out == "1|build #2");
}

TEST_CASE("app: a setup line in a bash fence runs in bash, and so does the printed retry",
          "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```bash\n./setup.sh <(echo fed)\n```\n");
    const auto deps = dir.path() / "deps-reachable";
    write_file(root / "setup.sh",
               std::format("#!/bin/sh\ntest -f '{}' || exit 1\ncat \"$1\" > ran\n", deps.string()));
    std::filesystem::permissions(root / "setup.sh", std::filesystem::perms::owner_all);
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "setup"});
    const auto failed = ensure_worktree(root, "demo", git.runner(), git.runner());
    REQUIRE(!failed.has_value());
    write_file(deps, "");
    // The printed retry, pasted into a POSIX shell, runs the same line in the same shell.
    const std::vector<std::string> retry{"sh", "-c", failed.error().fix};
    const auto retried = git.runner()(retry, dir.path());
    REQUIRE(retried.has_value());
    INFO(failed.error().fix << "\n" << retried->err);
    CHECK(retried->exit == 0);

    const auto wt = ensure_worktree(root, "demo", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(slurp(wt->path / "ran") == "fed\n");
}

// ---- pruning and stacks -------------------------------------------------------------------------

namespace {

// A configured and built CMake tree at `dir`: its own files, and `outputs` as its .ninja_log lists
// them, each written.
void cmake_tree(const std::filesystem::path& dir, const std::vector<std::string>& outputs) {
    write_file(dir / "CMakeCache.txt", "CMAKE_GENERATOR:INTERNAL=Ninja\n");
    write_file(dir / "build.ninja", "# generated\n");
    std::string log = "# ninja log v6\n";
    for (const auto& out : outputs) {
        log += "10\t20\t0\t" + out + "\t1a2b3c4d\n";
        write_file(dir / out, "built");
    }
    write_file(dir / ".ninja_log", log);
}

bool same(const std::filesystem::path& a, const std::filesystem::path& b) {
    return std::filesystem::weakly_canonical(a) == std::filesystem::weakly_canonical(b);
}

// A repo with a remote that ignores what a build makes, and a worktree per name whose branch
// holds one commit.
struct Pruning {
    TempDir dir;
    GitRunner git{dir.path()};
    std::filesystem::path root = make_repo(git, dir.path(), true);

    Pruning() {
        write_file(root / ".gitignore", "/build/\n/out/\n/tmp/\n/node_modules/\n.env\n");
        git.git(root, {"add", "-A"});
        git.git(root, {"commit", "-q", "-m", "ignore"});
        git.git(root, {"push", "-q", "origin", "main"});
    }

    std::filesystem::path worktree(const std::string& name) {
        auto wt = ensure_worktree(root, name, git.runner(), git.runner());
        REQUIRE(wt.has_value());
        write_file(wt->path / (name + ".txt"), name + "\n");
        git.git(wt->path, {"add", "-A"});
        git.git(wt->path, {"commit", "-q", "-m", name});
        return wt->path;
    }

    // Its branch lands on origin/main as it is (a merge that keeps its commits).
    void land(const std::filesystem::path& wt) {
        const auto branch = git.git(wt, {"branch", "--show-current"});
        git.git(root,
                {"merge", "-q", "--no-ff", "-m", "merge", branch.substr(0, branch.size() - 1)});
        git.git(root, {"push", "-q", "origin", "main"});
        git.git(root, {"fetch", "-q", "origin"});
    }

    std::string head(const std::filesystem::path& wt) {
        auto h = git.git(wt, {"rev-parse", "HEAD"});
        return h.substr(0, h.size() - 1);
    }

    // Processes are looked into before a removal: in a fake, empty /proc unless `real_proc`, so
    // that a process of this user the test cannot see into (an agent, a browser) changes nothing.
    PruneReport prune(PruneOptions options = {}, bool real_proc = false) {
        options.base = "origin/main";
        if (!real_proc) {
            options.proc = dir.path() / "proc";
            std::filesystem::create_directories(options.proc);
        }
        auto r = prune_worktrees(root, options, git.runner());
        INFO((r ? std::string{} : r.error().message));
        REQUIRE(r.has_value());
        return *r;
    }

    [[nodiscard]] std::string kept_why(const PruneReport& r,
                                       const std::filesystem::path& wt) const {
        for (const auto& [path, why] : r.kept) {
            if (same(path, wt)) {
                return why;
            }
        }
        return {};
    }
};

bool listed(const PruneReport& r, const std::filesystem::path& wt) {
    return std::ranges::any_of(r.quarantined, [&](const auto& p) {
        return p.filename().string().ends_with("-" + wt.filename().string());
    });
}

} // namespace

TEST_CASE("app: a merged worktree with something of its own is kept", "[app][worktree]") {
    Pruning p;
    // Failure first: each of these would be lost with the worktree.
    const auto notes = p.worktree("notes");
    p.land(notes);
    write_file(notes / "NOTES", "mine\n"); // untracked
    const auto secret = p.worktree("secret");
    p.land(secret);
    write_file(secret / ".env", "TOKEN=only-here\n"); // ignored, and not the main checkout's
    const auto open = p.worktree("open");             // not merged
    const auto changed = p.worktree("changed");
    p.land(changed);
    write_file(changed / "changed.txt", "edited\n");
    // In a build dir, but no build makes it again: a key saved there, what the guards kept.
    const auto buildenv = p.worktree("buildenv");
    p.land(buildenv);
    cmake_tree(buildenv / "build/debug", {"lol"});
    write_file(buildenv / "build/.env", "TOKEN=only-here\n");
    const auto guarded = p.worktree("guarded"); // lol's scratch, but kept/ is the user's
    p.land(guarded);
    write_file(guarded / "tmp/lol/x.log", "a run's log\n");
    write_file(guarded / "tmp/lol/kept/x", "moved aside by a guard\n");
    const auto scratchenv = p.worktree("scratchenv"); // a secret in lol's scratch: never scratch
    p.land(scratchenv);
    write_file(scratchenv / "tmp/lol/.env", "TOKEN=only-here\n");
    const auto envdir = p.worktree("envdir"); // under a `.env*` directory: as secret as `.env`
    p.land(envdir);
    write_file(envdir / "tmp/lol/.env.d/settings", "TOKEN=only-here\n");
    const auto testenv =
        p.worktree("testenv"); // a secret in a build tree's Testing/: not a product
    p.land(testenv);
    cmake_tree(testenv / "build/debug", {"lol"});
    write_file(testenv / "build/debug/Testing/.env", "TOKEN=only-here\n");
    const auto kept = p.worktree("kept");
    p.land(kept);
    write_file(kept / "tmp/lol/kept/calc.py", "the user's file, moved aside by a guard\n");

    const auto r = p.prune();
    CHECK(r.quarantined.empty());
    CHECK(p.kept_why(r, buildenv) == "ignored build/.env would be lost");
    CHECK(p.kept_why(r, kept).contains("tmp/"));
    CHECK(std::filesystem::exists(buildenv / "build/.env"));
    CHECK(std::filesystem::exists(kept / "tmp/lol/kept/calc.py"));
    CHECK(p.kept_why(r, guarded).contains("tmp/"));
    CHECK(std::filesystem::exists(guarded / "tmp/lol/kept/x"));
    CHECK(p.kept_why(r, scratchenv).contains("tmp/"));
    CHECK(std::filesystem::exists(scratchenv / "tmp/lol/.env"));
    CHECK(p.kept_why(r, envdir).contains("tmp/"));
    CHECK(std::filesystem::exists(envdir / "tmp/lol/.env.d/settings"));
    CHECK(p.kept_why(r, testenv) == "ignored build/debug/Testing/.env would be lost");
    CHECK(std::filesystem::exists(testenv / "build/debug/Testing/.env"));
    CHECK(p.kept_why(r, notes) == "untracked NOTES would be lost");
    CHECK(p.kept_why(r, secret) == "ignored .env would be lost");
    CHECK(p.kept_why(r, open) == "lol/open is not merged into origin/main");
    CHECK(p.kept_why(r, changed) == "changed changed.txt would be lost");
    for (const auto& wt : {notes, secret, open, changed}) {
        CHECK(std::filesystem::exists(wt / (wt.filename().string() + ".txt")));
    }
}

TEST_CASE("app: a merged worktree holding only build output goes to the trash, then away",
          "[app][worktree]") {
    Pruning p;
    write_file(p.root / ".env", "TOKEN=x\n"); // copied into each worktree: the same bytes
    const auto built = p.worktree("built");
    p.land(built);
    REQUIRE(std::filesystem::exists(built / ".env"));
    // Only what its build made: CMake's files, and the outputs its .ninja_log lists.
    cmake_tree(built / "build/debug", {"lol", "CMakeFiles/lol.dir/main.cpp.o", "tests/t"});
    write_file(built / "build/debug/compile_commands.json", "[]");
    write_file(built / "tmp/lol/x.log", "a run's log\n"); // lol's scratch: the next run makes more
    // A squash merge: its commit is not on main, but the forge merged this very head.
    const auto squashed = p.worktree("squashed");
    PruneOptions forge;
    forge.merged_heads.insert(p.head(squashed).substr(0, 12));

    const auto first = p.prune(forge);
    INFO(p.kept_why(first, built) << " / " << p.kept_why(first, squashed));
    REQUIRE(first.quarantined.size() == 2);
    CHECK(listed(first, built));
    CHECK(listed(first, squashed));
    CHECK_FALSE(std::filesystem::exists(built));
    for (const auto& moved : first.quarantined) {
        CHECK(same(moved.parent_path(), p.root / ".claude/worktrees/.trash"));
        const auto name = moved.filename().string();
        CHECK(std::filesystem::exists(moved / (name.substr(name.find('-') + 1) + ".txt")));
        if (name.ends_with("-built")) {
            CHECK(std::filesystem::exists(moved / "build/debug/lol")); // recoverable as it was
        }
    }
    CHECK(p.git.git(p.root, {"worktree", "list"}).contains(".trash"));

    // Within 7 days nothing leaves the trash.
    CHECK(p.prune().removed.empty());

    // Something appears in one while it waits: that one stays.
    write_file(first.quarantined.front() / "LATE", "written after the move\n");
    PruneOptions later;
    later.now = std::chrono::system_clock::now() + std::chrono::hours{24 * 8};
    const auto second = p.prune(later); // the forge's word is remembered from the move
    REQUIRE(second.removed.size() == 1);
    CHECK(same(second.removed.front(), first.quarantined.back()));
    CHECK_FALSE(std::filesystem::exists(first.quarantined.back()));
    CHECK(p.kept_why(second, first.quarantined.front()) == "untracked LATE would be lost");
    CHECK(std::filesystem::exists(first.quarantined.front() / "LATE"));
}

TEST_CASE("app: an ignored file nothing proves made again keeps the worktree where it is",
          "[app][worktree]") {
    namespace fs = std::filesystem;
    Pruning p;
    const auto elsewhere = p.dir.path() / "elsewhere";
    fs::create_directories(elsewhere);
    // Failure first: a directory's name proves nothing, nor does a build tree around it.
    const auto testing = p.worktree("testing");
    p.land(testing);
    cmake_tree(testing / "build/debug", {"lol"});
    write_file(testing / "build/debug/Testing/notes.txt", "testing notes\n");
    const auto cmake = p.worktree("cmake");
    p.land(cmake);
    cmake_tree(cmake / "build/debug", {"lol"});
    write_file(cmake / "build/debug/CMakeFiles/notes.txt", "cmake notes\n");
    const auto linked = p.worktree("linked"); // a link no build made, to what is not ours
    p.land(linked);
    fs::create_directories(linked / "build");
    fs::create_directory_symlink(elsewhere, linked / "build/cache");
    const auto deps = p.worktree("deps");
    p.land(deps);
    write_file(deps / "node_modules/x/index.js", "dep");

    const auto r = p.prune();
    CHECK(r.quarantined.empty());
    CHECK(p.kept_why(r, testing) == "ignored build/debug/Testing/notes.txt would be lost");
    CHECK(p.kept_why(r, cmake) == "ignored build/debug/CMakeFiles/notes.txt would be lost");
    CHECK(p.kept_why(r, linked) == "ignored build/cache would be lost");
    CHECK(p.kept_why(r, deps) == "ignored node_modules/x/index.js would be lost");
    CHECK(slurp(testing / "build/debug/Testing/notes.txt") == "testing notes\n");
    CHECK(slurp(cmake / "build/debug/CMakeFiles/notes.txt") == "cmake notes\n");
    CHECK(fs::is_symlink(linked / "build/cache"));
    CHECK_FALSE(fs::exists(p.root / "tmp/lol/kept")); // nothing copied anywhere
}

namespace {

// A child that keeps a hold on `file` until it is killed, as an editor does on what it saves: an
// fd (`sh`, fd 3), or a shared writable mapping whose fd it closed (`python3`).
struct Holder {
    pid_t pid = -1;
    std::string file;

    Holder(std::string program, std::string script, const std::filesystem::path& held)
        : file(held.string()) {
        std::string c = "-c";
        std::array<char*, 5> argv{program.data(), c.data(), script.data(), file.data(), nullptr};
        if (::posix_spawnp(&pid, program.c_str(), nullptr, nullptr, argv.data(), environ) != 0) {
            pid = -1;
        }
    }

    static Holder fd(const std::filesystem::path& held) {
        return {"sh", "exec 3< \"$0\"; exec sleep 60", held};
    }

    static Holder mapping(const std::filesystem::path& held) {
        return {
            "python3",
            // libc's mmap, not Python's: that one keeps a dup of the fd.
            "import ctypes, os, sys, time\n"
            "libc = ctypes.CDLL(None)\n"
            "libc.mmap.restype = ctypes.c_void_p\n"
            "libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int,\n"
            "                      ctypes.c_int, ctypes.c_int, ctypes.c_long]\n"
            "fd = os.open(sys.argv[1], os.O_RDWR)\n"
            "assert libc.mmap(None, os.fstat(fd).st_size, 3, 1, fd, 0) not in (None, 2**64 - 1)\n"
            "os.close(fd)  # PROT_READ|PROT_WRITE, MAP_SHARED: still writes the file\n"
            "time.sleep(60)\n",
            held};
    }

    Holder(const Holder&) = delete;
    Holder& operator=(const Holder&) = delete;
    Holder(Holder&&) = delete;
    Holder& operator=(Holder&&) = delete;

    // Whether it holds the file yet, by fd 3 or a mapping: waited for, up to 10 s.
    [[nodiscard]] bool holding() const {
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (pid > 0 && std::chrono::steady_clock::now() < give_up) {
            std::error_code ec;
            const auto fd = std::filesystem::read_symlink(std::format("/proc/{}/fd/3", pid), ec);
            if (fd == file || slurp(std::format("/proc/{}/maps", pid)).contains(file)) {
                return true;
            }
            std::this_thread::yield();
        }
        return false;
    }

    void end() {
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            int status = 0;
            ::waitpid(pid, &status, 0);
            pid = -1;
        }
    }

    ~Holder() { end(); }
};

} // namespace

namespace {

// A worktree that went to the trash holding only build output: `build/debug/lol` its build made.
std::filesystem::path trashed_build(Pruning& p, const std::string& name) {
    const auto wt = p.worktree(name);
    p.land(wt);
    cmake_tree(wt / "build/debug", {"lol"});
    const auto first = p.prune();
    REQUIRE(first.quarantined.size() == 1);
    return first.quarantined.front();
}

PruneOptions eight_days_on() {
    PruneOptions later;
    later.now = std::chrono::system_clock::now() + std::chrono::hours{24 * 8};
    return later;
}

} // namespace

TEST_CASE("app: a worktree something holds open is not deleted from the trash",
          "[app][worktree][concurrency]") {
    namespace fs = std::filesystem;
    Pruning p;
    const auto trashed = trashed_build(p, "held");
    auto editor = Holder::fd(trashed / "build/debug/lol");
    REQUIRE(editor.holding());

    const auto held = p.prune(eight_days_on(), true);
    CHECK(held.removed.empty());
    CHECK(p.kept_why(held, trashed).contains("/build/debug/lol open"));
    CHECK(slurp(trashed / "build/debug/lol") == "built"); // back where it was
    CHECK_FALSE(fs::exists(trashed.parent_path() / ("deleting-" + trashed.filename().string())));

    editor.end();
    const auto freed = p.prune(eight_days_on()); // nothing else in the way
    CHECK(freed.removed.size() == 1);
    CHECK_FALSE(fs::exists(trashed));
}

TEST_CASE("app: a worktree something maps is not deleted from the trash, its fd closed or not",
          "[app][worktree][concurrency]") {
    Pruning p;
    const auto trashed = trashed_build(p, "mapped");
    auto writer = Holder::mapping(trashed / "build/debug/lol");
    REQUIRE(writer.holding());

    const auto held = p.prune(eight_days_on(), true);
    CHECK(held.removed.empty());
    INFO(p.kept_why(held, trashed));
    CHECK(p.kept_why(held, trashed).contains("maps "));
    CHECK(slurp(trashed / "build/debug/lol") == "built");
}

TEST_CASE("app: a process of this user that cannot be looked into keeps the trash as it is",
          "[app][worktree]") {
    namespace fs = std::filesystem;
    if (::geteuid() == 0) {
        SKIP("root reads every /proc entry: no denial to fake");
    }
    Pruning p;
    const auto trashed = trashed_build(p, "unknown");
    // A non-dumpable process: its fds are there, but not to be read.
    const auto proc = p.dir.path() / "fakeproc";
    fs::create_directories(proc / "4242/fd");
    const auto me = std::to_string(::geteuid());
    write_file(proc / "4242/status", std::format("Name:\tx\nUid:\t{0}\t{0}\t{0}\t{0}\n", me));
    fs::permissions(proc / "4242/fd", fs::perms::none);

    struct Restore {
        fs::path dir;

        ~Restore() {
            std::error_code ec;
            fs::permissions(dir, fs::perms::owner_all, ec);
        }
    } restore{proc / "4242/fd"};

    auto later = eight_days_on();
    later.proc = proc;

    const auto r = p.prune(later, true);
    CHECK(r.removed.empty());
    CHECK(p.kept_why(r, trashed).contains("process 4242 cannot be looked into"));
    CHECK(fs::exists(trashed / "build/debug/lol"));
}

TEST_CASE("app: another user's process that cannot be looked into keeps a trashed worktree",
          "[app][worktree]") {
    namespace fs = std::filesystem;
    if (::geteuid() == 0) {
        SKIP("root reads every /proc entry: no denial to fake");
    }
    Pruning p;
    const auto trashed = trashed_build(p, "otheruser");
    // A root editor could hold this user's file open: its uid is no reason to skip it, and its
    // unreadable fds make the scan inconclusive.
    const auto proc = p.dir.path() / "fakeproc";
    fs::create_directories(proc / "4343/fd");
    write_file(proc / "4343/status", "Name:\teditor\nUid:\t0\t0\t0\t0\n");
    fs::permissions(proc / "4343/fd", fs::perms::none);

    struct Restore {
        fs::path dir;

        ~Restore() {
            std::error_code ec;
            fs::permissions(dir, fs::perms::owner_all, ec);
        }
    } restore{proc / "4343/fd"};

    auto later = eight_days_on();
    later.proc = proc;

    const auto r = p.prune(later, true);
    CHECK(r.removed.empty());
    CHECK(p.kept_why(r, trashed).contains("process 4343 cannot be looked into"));
    CHECK(fs::exists(trashed / "build/debug/lol"));
}

TEST_CASE("app: an .env a build tree's .ninja_log names is still never let go", "[app][worktree]") {
    Pruning p;
    const auto wt = p.worktree("rootbuild");
    p.land(wt);
    // An in-source build at the worktree's top that claims to write `.env`, which the main
    // checkout does not have: no copy, no proof that outranks a secret.
    {
        auto exclude = slurp(p.root / ".git/info/exclude");
        write_file(p.root / ".git/info/exclude", exclude + "/build.ninja\n/.ninja_log\n");
    }
    cmake_tree(wt, {});
    write_file(wt / ".ninja_log", "# ninja log v6\n10\t20\t0\t.env\t1a2b3c4d\n");
    write_file(wt / ".env", "TOKEN=only-here\n");
    std::filesystem::remove(wt / "CMakeCache.txt"); // build.ninja alone makes it a build tree

    const auto r = p.prune();
    CHECK(r.quarantined.empty());
    CHECK(p.kept_why(r, wt) == "ignored .env would be lost");
    CHECK(slurp(wt / ".env") == "TOKEN=only-here\n");
}

TEST_CASE("app: a branch stacked on a merged PR gets the base merged in", "[app][worktree]") {
    Pruning p;
    const auto base = p.worktree("base");
    p.git.git(base, {"push", "-q", "origin", "lol/base"});
    const auto merged_head = p.head(base);
    // `top` is stacked on `base`: base's commit, then its own.
    const auto top = p.worktree("top");
    p.git.git(top, {"reset", "-q", "--hard", "lol/base"});
    write_file(top / "top.txt", "top\n");
    p.git.git(top, {"add", "-A"});
    p.git.git(top, {"commit", "-q", "-m", "top"});
    // `base` lands as one squashed commit: its own commit is on main in no form git recognises.
    p.git.git(p.root, {"merge", "-q", "--squash", "lol/base"});
    p.git.git(p.root, {"commit", "-q", "-m", "base (#1)"});
    p.git.git(p.root, {"push", "-q", "origin", "main"});

    // Uncommitted work is never merged into.
    write_file(top / "top.txt", "half done\n");
    const auto dirty = restack_worktree(top, "main", merged_head, p.git.runner());
    REQUIRE_FALSE(dirty.has_value());
    CHECK(dirty.error().message.contains("uncommitted"));
    p.git.git(top, {"checkout", "-q", "--", "top.txt"});

    CHECK(restack_worktree(base, "main", merged_head, p.git.runner()) == Restacked::not_stacked);
    const auto done = restack_worktree(top, "main", merged_head, p.git.runner());
    INFO((done ? std::string{} : done.error().message));
    REQUIRE(done == Restacked::merged);
    // No history rewritten (no force-push), and the PR's diff against main is its own change.
    CHECK(p.git.git(top, {"merge-base", "--is-ancestor", "origin/main", "HEAD"}).empty());
    CHECK(p.git.git(top, {"diff", "--name-only", "origin/main", "HEAD"}) == "top.txt\n");
}

TEST_CASE("app: a base that starts tracking a file the stack ignores is not merged over it",
          "[app][worktree]") {
    Pruning p;
    const auto base = p.worktree("base");
    p.git.git(base, {"push", "-q", "origin", "lol/base"});
    const auto merged_head = p.head(base);
    const auto top = p.worktree("top");
    p.git.git(top, {"reset", "-q", "--hard", "lol/base"});
    write_file(top / "top.txt", "top\n");
    p.git.git(top, {"add", "-A"});
    p.git.git(top, {"commit", "-q", "-m", "top"});
    write_file(top / "out/settings.json", "the stack's own, ignored\n");
    // main lands base and, beside it, starts tracking out/settings.json.
    p.git.git(p.root, {"merge", "-q", "--squash", "lol/base"});
    write_file(p.root / "out/settings.json", "main's\n");
    p.git.git(p.root, {"add", "-f", "out/settings.json"});
    p.git.git(p.root, {"commit", "-q", "-m", "base (#1)"});
    p.git.git(p.root, {"push", "-q", "origin", "main"});

    const auto refused = restack_worktree(top, "main", merged_head, p.git.runner());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored out/"));
    CHECK(slurp(top / "out/settings.json") == "the stack's own, ignored\n");
}

TEST_CASE("app: a base that renames a tracked file onto one the stack ignores is not merged",
          "[app][worktree]") {
    Pruning p;
    const auto base = p.worktree("base");
    write_file(base / "env.example", "TOKEN=fill-me-in\n");
    p.git.git(base, {"add", "-A"});
    p.git.git(base, {"commit", "-q", "-m", "template"});
    p.git.git(base, {"push", "-q", "origin", "lol/base"});
    const auto merged_head = p.head(base);
    const auto top = p.worktree("top");
    p.git.git(top, {"reset", "-q", "--hard", "lol/base"});
    write_file(top / "top.txt", "top\n");
    p.git.git(top, {"add", "-A"});
    p.git.git(top, {"commit", "-q", "-m", "top"});
    write_file(top / ".env", "TOKEN=the-only-copy\n"); // ignored here
    // main lands base, then moves the template onto .env as it is: git sees a rename.
    p.git.git(p.root, {"merge", "-q", "--squash", "lol/base"});
    p.git.git(p.root, {"commit", "-q", "-m", "base (#1)"});
    std::filesystem::rename(p.root / "env.example", p.root / ".env");
    p.git.git(p.root, {"rm", "-q", "--cached", "env.example"});
    p.git.git(p.root, {"add", "-f", ".env"});
    p.git.git(p.root, {"commit", "-q", "-m", "track .env"});
    p.git.git(p.root, {"push", "-q", "origin", "main"});

    const auto refused = restack_worktree(top, "main", merged_head, p.git.runner());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored .env"));
    CHECK(slurp(top / ".env") == "TOKEN=the-only-copy\n");
}

TEST_CASE("app: two prunes at once move a worktree once and lose nothing",
          "[app][worktree][concurrency]") {
    Pruning p;
    const auto done = p.worktree("done");
    p.land(done);
    cmake_tree(done / "build/debug", {"out"});
    // Each with its own runner: two lol processes, one repo.
    GitRunner a{p.dir.path()};
    GitRunner b{p.dir.path()};
    PruneOptions options;
    options.base = "origin/main";
    std::expected<PruneReport, Error> ra = PruneReport{};
    std::expected<PruneReport, Error> rb = PruneReport{};
    {
        std::jthread ta([&] { ra = prune_worktrees(p.root, options, a.runner()); });
        std::jthread tb([&] { rb = prune_worktrees(p.root, options, b.runner()); });
    }
    REQUIRE(ra.has_value());
    REQUIRE(rb.has_value());
    CHECK(ra->quarantined.size() + rb->quarantined.size() == 1);
    std::vector<std::filesystem::path> trashed;
    for (const auto& e : std::filesystem::directory_iterator(p.root / ".claude/worktrees/.trash")) {
        trashed.push_back(e.path());
    }
    REQUIRE(trashed.size() == 1);
    CHECK(slurp(trashed.front() / "done.txt") == "done\n");
    CHECK(std::filesystem::exists(trashed.front() / "build/debug/out"));
    CHECK_FALSE(std::filesystem::exists(done));
}

TEST_CASE("app: a worktree never committed to is not merged, only cut from the base",
          "[app][worktree]") {
    Pruning p;
    const auto fresh = ensure_worktree(p.root, "fresh", p.git.runner(), p.git.runner());
    REQUIRE(fresh.has_value());
    const auto r = p.prune();
    CHECK(r.quarantined.empty());
    CHECK(p.kept_why(r, fresh->path) ==
          "lol/fresh has no commits of its own yet: work not started is not merged");
    CHECK(std::filesystem::exists(fresh->path));
}

namespace {

// Counts the setups that waited for a heavy slot.
class CountingGate final : public lol::tools::HeavyGate {
public:
    std::vector<std::string> labels;

    boost::asio::awaitable<std::expected<std::unique_ptr<lol::tools::HeavyLease>, std::string>>
    acquire(std::string label) override {
        labels.push_back(std::move(label));
        co_return std::make_unique<lol::tools::HeavyLease>();
    }
};

} // namespace

TEST_CASE("app: a live agent's worktree is never pruned; its setup waits for a heavy slot",
          "[app][worktree][concurrency]") {
    Pruning p;
    write_file(p.root / "setup.sh", "#!/bin/sh\nmkdir -p tmp/lol && echo ran >> tmp/lol/ran\n");
    std::filesystem::permissions(p.root / "setup.sh",
                                 std::filesystem::perms::owner_exec,
                                 std::filesystem::perm_options::add);
    write_file(p.root / "CLAUDE.md", "## Commands\n```\n./setup.sh   # install deps\n```\n");
    p.git.git(p.root, {"add", "-A"});
    p.git.git(p.root, {"commit", "-q", "-m", "setup"});
    p.git.git(p.root, {"push", "-q", "origin", "main"});

    boost::asio::io_context io;
    boost::asio::thread_pool pool{2};
    CountingGate gate;
    GitWorktrees trees{p.root, p.git.runner(), pool.get_executor(), &gate};
    auto lease = lol::test::run(io, trees.open("busy"));
    INFO((lease ? std::string{} : lease.error()));
    REQUIRE(lease.has_value());
    const auto busy = lease->path;
    CHECK(same(busy, p.root / ".claude/worktrees/busy"));
    CHECK(gate.labels == std::vector<std::string>{"worktree setup busy"});
    CHECK(slurp(busy / "tmp/lol/ran") == "ran\n");
    // Set up once: opened again, it neither waits nor runs it.
    {
        auto again = lol::test::run(io, trees.open("busy"));
        REQUIRE(again.has_value());
        CHECK(gate.labels.size() == 1);
    }

    write_file(busy / "busy.txt", "busy\n");
    p.git.git(busy, {"add", "busy.txt"});
    p.git.git(busy, {"commit", "-q", "-m", "busy"});
    p.land(busy);
    cmake_tree(busy / "build/debug", {"out"});
    const auto held = p.prune();
    CHECK(held.quarantined.empty());
    CHECK(p.kept_why(held, busy) == "a live agent holds it");

    lease->hold.reset(); // the agent is gone
    const auto freed = p.prune();
    CHECK(listed(freed, busy));
    pool.join();
}

TEST_CASE("app: a worktree opened from inside another is the main checkout's, never nested",
          "[app][worktree]") {
    Pruning p;
    const auto outer = ensure_worktree(p.root, "a", p.git.runner(), p.git.runner());
    REQUIRE(outer.has_value());
    // Failure first: from inside `lol -w a`, a worker's worktree went under a/.claude/worktrees.
    const auto inner = ensure_worktree(outer->path, "b", p.git.runner(), p.git.runner());
    INFO((inner ? std::string{} : inner.error().message));
    REQUIRE(inner.has_value());
    CHECK(same(inner->path, p.root / ".claude/worktrees/b"));
    CHECK_FALSE(std::filesystem::exists(outer->path / ".claude/worktrees/b"));
}

TEST_CASE("app: a repo whose git dir is elsewhere still opens worktrees in its main checkout",
          "[app][worktree]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = dir.path() / "repo";
    std::filesystem::create_directories(root);
    git.git(root,
            {"init", "-q", "-b", "main", "--separate-git-dir", (dir.path() / "repo.git").string()});
    write_file(root / "README.md", "# fixture\n");
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "init"});
    const auto outer = ensure_worktree(root, "a", git.runner(), git.runner());
    REQUIRE(outer.has_value());
    const auto inner = ensure_worktree(outer->path, "b", git.runner(), git.runner());
    INFO((inner ? std::string{} : inner.error().message));
    REQUIRE(inner.has_value());
    CHECK(same(inner->path, root / ".claude/worktrees/b"));
    CHECK_FALSE(std::filesystem::exists(outer->path / ".claude/worktrees/b"));
}

TEST_CASE("app: opening a worktree drops only its own stale record, never another's",
          "[app][worktree]") {
    Pruning p;
    const auto a = ensure_worktree(p.root, "a", p.git.runner(), p.git.runner());
    const auto away = ensure_worktree(p.root, "away", p.git.runner(), p.git.runner());
    REQUIRE(a.has_value());
    REQUIRE(away.has_value());
    // `a` removed by hand; `away` only out of sight (a drive not mounted now).
    std::filesystem::remove_all(a->path);
    std::filesystem::remove_all(away->path);
    const auto again = ensure_worktree(p.root, "a", p.git.runner(), p.git.runner());
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again.has_value());
    CHECK(std::filesystem::exists(again->path / "README.md"));
    CHECK(p.git.git(p.root, {"worktree", "list", "--porcelain"})
              .contains("/.claude/worktrees/away\n"));
}

TEST_CASE("app: a checkout that comes back while its stale record is dropped loses nothing",
          "[app][worktree]") {
    Pruning p;
    const auto wt = ensure_worktree(p.root, "mnt", p.git.runner(), p.git.runner());
    REQUIRE(wt.has_value());
    write_file(wt->path / ".env", "TOKEN=mine\n"); // ignored: git's removal would not keep it
    const auto away = p.dir.path() / "unmounted";
    std::filesystem::rename(wt->path, away);
    // Mounted again just after the open looked and found nothing there: at its second git call.
    int calls = 0;
    const RunCommand remounting = [&](std::span<const std::string> argv,
                                      const std::filesystem::path& cwd) {
        if (++calls == 2) {
            std::filesystem::rename(away, wt->path);
        }
        return p.git.runner()(argv, cwd);
    };
    // The reopen fails (the path is there again) or succeeds; either way nothing is lost.
    [[maybe_unused]] const auto reopened =
        ensure_worktree(p.root, "mnt", remounting, p.git.runner());
    REQUIRE(calls >= 2);
    CHECK(slurp(wt->path / ".env") == "TOKEN=mine\n");
    CHECK(std::filesystem::exists(wt->path / "README.md"));
}

TEST_CASE("app: a pruned or removed name opens again on a fresh branch, never a merged one",
          "[app][worktree]") {
    Pruning p;
    const auto done = p.worktree("done");
    p.land(done);
    REQUIRE(listed(p.prune(), done));
    // Failure first: lol/done was still checked out in the trash, so the name was dead.
    const auto again = ensure_worktree(p.root, "done", p.git.runner(), p.git.runner());
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again.has_value());
    CHECK(again->created);
    CHECK(p.head(again->path) == p.head(p.root));
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/trash/*-done"}).contains("lol/trash/"));

    // A merged branch whose worktree was deleted by hand: git's record is pruned, and the landed
    // PR is not joined again.
    const auto gone = p.worktree("gone");
    p.land(gone);
    std::filesystem::remove_all(gone);
    const auto back = ensure_worktree(p.root, "gone", p.git.runner(), p.git.runner());
    INFO((back ? std::string{} : back.error().message));
    REQUIRE(back.has_value());
    CHECK(p.head(back->path) == p.head(p.root));

    // Work not merged is joined, as before.
    const auto open = p.worktree("open");
    const auto open_head = p.head(open);
    p.git.git(p.root, {"worktree", "remove", "--force", open.string()});
    const auto joined = ensure_worktree(p.root, "open", p.git.runner(), p.git.runner());
    REQUIRE(joined.has_value());
    CHECK(p.head(joined->path) == open_head);
}

TEST_CASE("app: a trashed worktree's removal deletes only lol's own branch", "[app][worktree]") {
    Pruning p;
    const auto done = p.worktree("done");
    p.git.git(done, {"switch", "-q", "-c", "keep-me"}); // the user's branch now
    write_file(done / "more.txt", "more\n");
    p.git.git(done, {"add", "-A"});
    p.git.git(done, {"commit", "-q", "-m", "more"});
    p.land(done);
    PruneOptions later;
    later.now = std::chrono::system_clock::now();
    REQUIRE(listed(p.prune(later), done));
    later.now += kTrashFor + std::chrono::hours{1};
    const auto r = p.prune(later);
    CHECK(r.removed.size() == 1);
    CHECK(p.git.git(p.root, {"branch", "--list", "keep-me"}).contains("keep-me"));
}

TEST_CASE("app: a worktree left as it was found goes with its branch; one with work stays",
          "[app][worktree]") {
    Pruning p;
    const auto unused = ensure_worktree(p.root, "unused", p.git.runner(), p.git.runner());
    REQUIRE(unused.has_value());
    cmake_tree(unused->path / "build/debug", {"out"}); // only what a build makes again
    const auto worked = p.worktree("worked");
    const auto dirty = ensure_worktree(p.root, "dirty", p.git.runner(), p.git.runner());
    REQUIRE(dirty.has_value());
    write_file(dirty->path / "notes.txt", "mine\n");

    CHECK(discard_unused(worked, p.git.runner()).error() == "lol/worked has commits of its own");
    CHECK(discard_unused(dirty->path, p.git.runner()).error() ==
          "untracked notes.txt would be lost");
    {
        const auto held = hold_live(unused->path);
        REQUIRE(held.has_value());
        CHECK(discard_unused(unused->path, p.git.runner()).error() == "a live agent holds it");
    }
    const auto gone = discard_unused(unused->path, p.git.runner());
    INFO((gone ? std::string{} : gone.error()));
    REQUIRE(gone.has_value());
    CHECK_FALSE(std::filesystem::exists(unused->path));
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/unused"}).empty());
    CHECK_FALSE(p.git.git(p.root, {"worktree", "list"}).contains("unused"));
    CHECK(std::filesystem::exists(worked / "worked.txt"));
    CHECK(std::filesystem::exists(dirty->path / "notes.txt"));
}

TEST_CASE("app: an ignored file that appears after the check stops an unused worktree's removal",
          "[app][worktree]") {
    Pruning p;
    const auto unused = ensure_worktree(p.root, "late", p.git.runner(), p.git.runner());
    REQUIRE(unused.has_value());
    const auto env = unused->path / ".env";
    // Something writes the ignored .env right after the first look at what would be lost.
    bool written = false;
    const RunCommand racing = [&](std::span<const std::string> argv,
                                  const std::filesystem::path& cwd) {
        auto r = p.git.runner()(argv, cwd);
        if (!written && std::ranges::find(argv, "--ignored") != argv.end()) {
            write_file(env, "TOKEN=mine\n");
            written = true;
        }
        return r;
    };
    const auto gone = discard_unused(unused->path, racing);
    REQUIRE(written);
    REQUIRE_FALSE(gone.has_value());
    CHECK(gone.error() == "ignored .env would be lost");
    CHECK(slurp(env) == "TOKEN=mine\n");
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/late"}).contains("lol/late"));
    CHECK(p.git.git(p.root, {"worktree", "list"}).contains("/.claude/worktrees/late "));
}

TEST_CASE("app: a directory held open across the move keeps an unused worktree",
          "[app][worktree]") {
    Pruning p;
    const auto unused = ensure_worktree(p.root, "held", p.git.runner(), p.git.runner());
    REQUIRE(unused.has_value());
    // Opened before the move: through it, a file can still be made after every check.
    const int dir_fd = ::open(unused->path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    REQUIRE(dir_fd >= 0);
    const auto gone = discard_unused(unused->path, p.git.runner());
    ::close(dir_fd);
    REQUIRE_FALSE(gone.has_value());
    CHECK(gone.error().contains(std::format("process {} has", ::getpid())));
    CHECK(std::filesystem::exists(unused->path / "README.md"));
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/held"}).contains("lol/held"));
    // Let go, it goes.
    REQUIRE(discard_unused(unused->path, p.git.runner()).has_value());
    CHECK_FALSE(std::filesystem::exists(unused->path));
}

TEST_CASE("app: a worktree of a repo with a submodule holds the submodule's files",
          "[app][worktree]") {
    TempDir dir;
    GitRunner git{dir.path()};
    write_file(dir.path() / ".gitconfig", "[protocol \"file\"]\n\tallow = always\n");
    const auto sub = dir.path() / "subrepo";
    std::filesystem::create_directories(sub);
    git.git(sub, {"init", "-q", "-b", "main"});
    write_file(sub / "s.txt", "from the submodule\n");
    git.git(sub, {"add", "-A"});
    git.git(sub, {"commit", "-q", "-m", "s"});
    const auto root = make_repo(git, dir.path(), false);
    git.git(root, {"submodule", "add", "-q", sub.string(), "sub"});
    git.git(root, {"commit", "-q", "-m", "sub"});

    // Failure first: `git worktree add` leaves sub/ empty.
    const auto wt = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(slurp(wt->path / "sub/s.txt") == "from the submodule\n");
    CHECK(wt->note.empty());

    // One that cannot be fetched: the worktree still opens, and the note says why sub/ is empty.
    std::filesystem::remove_all(sub);
    const auto other = ensure_worktree(root, "other", git.runner(), git.runner());
    REQUIRE(other.has_value());
    CHECK(other->note.contains("submodules could not be checked out"));
}

TEST_CASE("app: a submodule a later revision adds is checked out when the worktree reopens",
          "[app][worktree]") {
    TempDir dir;
    GitRunner git{dir.path()};
    write_file(dir.path() / ".gitconfig", "[protocol \"file\"]\n\tallow = always\n");
    const auto make_sub = [&](const std::string& name) {
        const auto sub = dir.path() / name;
        std::filesystem::create_directories(sub);
        git.git(sub, {"init", "-q", "-b", "main"});
        write_file(sub / "s.txt", "from " + name + "\n");
        git.git(sub, {"add", "-A"});
        git.git(sub, {"commit", "-q", "-m", "s"});
        return sub;
    };
    const auto root = make_repo(git, dir.path(), false);
    git.git(root, {"submodule", "add", "-q", make_sub("one").string(), "one"});
    git.git(root, {"commit", "-q", "-m", "one"});
    const auto first = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(first.has_value());
    REQUIRE(slurp(first->path / "one/s.txt") == "from one\n");

    // main gains a second submodule; the worktree moves to it, and its directory is empty.
    git.git(root, {"submodule", "add", "-q", make_sub("two").string(), "two"});
    git.git(root, {"commit", "-q", "-m", "two"});
    git.git(first->path, {"merge", "-q", "--ff-only", "main"});
    REQUIRE_FALSE(std::filesystem::exists(first->path / "two/s.txt"));
    const auto again = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again.has_value());
    CHECK(again->note.empty());
    CHECK(slurp(again->path / "two/s.txt") == "from two\n");
    CHECK(slurp(again->path / "one/s.txt") == "from one\n");
}

TEST_CASE("app: a worktree with checked-out submodules is kept, untouched, with the reason",
          "[app][worktree]") {
    Pruning p;
    write_file(p.dir.path() / ".gitconfig", "[protocol \"file\"]\n\tallow = always\n");
    const auto sub = p.dir.path() / "subrepo";
    std::filesystem::create_directories(sub);
    p.git.git(sub, {"init", "-q", "-b", "main"});
    write_file(sub / "s.txt", "from the submodule\n");
    p.git.git(sub, {"add", "-A"});
    p.git.git(sub, {"commit", "-q", "-m", "s"});
    p.git.git(p.root, {"submodule", "add", "-q", sub.string(), "sub"});
    p.git.git(p.root, {"commit", "-q", "-m", "sub"});
    p.git.git(p.root, {"push", "-q", "origin", "main"});

    // Opened, never worked on: git refuses to move or remove it, so lol says why it stays.
    const auto unused = ensure_worktree(p.root, "unused", p.git.runner(), p.git.runner());
    REQUIRE(unused.has_value());
    REQUIRE(std::filesystem::exists(unused->path / "sub/s.txt"));
    const auto discarded = discard_unused(unused->path, p.git.runner());
    REQUIRE_FALSE(discarded.has_value());
    CHECK(discarded.error().contains("submodules are checked out"));
    CHECK(std::filesystem::exists(unused->path / "sub/s.txt"));

    // Merged: kept by the prune too, with the same reason, nothing moved.
    const auto done = p.worktree("done");
    p.land(done);
    const auto r = p.prune();
    CHECK_FALSE(listed(r, done));
    CHECK(p.kept_why(r, done).contains("submodules are checked out"));
    CHECK(std::filesystem::exists(done / "sub/s.txt"));
}

TEST_CASE("app: a submodule that failed once is tried again on reopen, setup done or not",
          "[app][worktree]") {
    TempDir dir;
    GitRunner git{dir.path()};
    write_file(dir.path() / ".gitconfig", "[protocol \"file\"]\n\tallow = always\n");
    const auto sub = dir.path() / "subrepo";
    std::filesystem::create_directories(sub);
    git.git(sub, {"init", "-q", "-b", "main"});
    write_file(sub / "s.txt", "from the submodule\n");
    git.git(sub, {"add", "-A"});
    git.git(sub, {"commit", "-q", "-m", "s"});
    const auto root = make_repo(git, dir.path(), false);
    git.git(root, {"submodule", "add", "-q", sub.string(), "sub"});
    write_file(root / "CLAUDE.md", "## Commands\n```\n./scripts/bootstrap.sh\n```\n");
    write_file(root / "scripts" / "bootstrap.sh", "#!/bin/sh\nexit 0\n");
    std::filesystem::permissions(root / "scripts" / "bootstrap.sh",
                                 std::filesystem::perms::owner_all);
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "sub"});

    // The submodule's remote is out of reach; the project's setup succeeds.
    const auto away = dir.path() / "subrepo-away";
    std::filesystem::rename(sub, away);
    const auto first = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(first.has_value());
    CHECK(first->note.contains("submodules could not be checked out"));

    std::filesystem::rename(away, sub);
    const auto again = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again.has_value());
    CHECK(again->note.empty());
    CHECK(slurp(again->path / "sub/s.txt") == "from the submodule\n");
}
