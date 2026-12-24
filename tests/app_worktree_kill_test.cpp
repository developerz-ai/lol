// lol or its git killed while a worktree is made, moved or followed: what the next lol makes of it.
#include "lol/app/worktree.hpp"

#include "support/app_fakes.hpp"
#include "support/worktree_fixture.hpp"
#include <sys/resource.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>

using namespace lol::app;
using namespace lol::app::test;

namespace {

namespace fs = std::filesystem;

struct Killed {};

// git as lol runs it until lol is killed: right before step `at`, counted from 0. A call that only
// reads is one step; one that changes something is two, before it and after it, ahead of all that
// lol would do next.
RunCommand killed_at(GitRunner& git, std::size_t at, std::size_t& steps) {
    return [&git, &steps, at](std::span<const std::string> argv, const fs::path& cwd) {
        const auto step = [&] {
            if (steps++ == at) {
                throw Killed{};
            }
        };
        step();
        auto r = git.runner()(argv, cwd);
        if (std::ranges::any_of(argv, [](std::string_view word) {
                return word == "add" || word == "move" || word == "-m" || word == "-D" ||
                       word == "-c";
            })) {
            step();
        }
        return r;
    };
}

// A repo whose checkouts stop at the fourth of its six files for as long as `slow` says so.
struct SlowCheckout : Pruning {
    SlowCheckout() {
        write_file(root / ".gitattributes", "f4.txt filter=slow\n");
        for (int i = 1; i <= 6; ++i) {
            write_file(root / std::format("f{}.txt", i), std::format("file {}\n", i));
        }
        slow("cat");
        git.git(root, {"config", "filter.slow.clean", "cat"});
        git.git(root, {"add", "-A"});
        git.git(root, {"commit", "-q", "-m", "six files"});
    }

    void slow(const std::string& smudge) {
        git.git(root, {"config", "filter.slow.smudge", smudge});
    }

    // `lol -w x`, its git killed in the middle of the checkout, as a timeout or an exit kills it:
    // the whole process group at once.
    fs::path half_made() {
        slow("kill -9 0");
        CHECK_FALSE(ensure_worktree(root, "x", git.runner(), git.runner()).has_value());
        slow("cat");
        const auto tree = root / ".claude/worktrees/x";
        REQUIRE(fs::exists(tree / "f1.txt"));
        REQUIRE_FALSE(fs::exists(tree / "f6.txt"));
        return tree;
    }
};

} // namespace

TEST_CASE("app: a checkout that git was killed in is made anew, never worked in as it is",
          "[app][worktree]") {
    SlowCheckout p;
    const auto tree = p.half_made();

    // Failure first: it was reused, every file of the commit staged as deleted in it, and the next
    // commit there would have deleted them.
    const auto again = ensure_worktree(p.root, "x", p.git.runner(), p.git.runner());
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again.has_value());
    CHECK(slurp(tree / "f4.txt") == "file 4\n");
    CHECK(slurp(tree / "f6.txt") == "file 6\n");
    CHECK(p.git.git(tree, {"status", "--porcelain"}).empty());
    CHECK(p.git.git(tree, {"branch", "--show-current"}) == "lol/x\n");
}

TEST_CASE("app: a half made checkout with something of somebody's in it is refused, and stays",
          "[app][worktree]") {
    SlowCheckout p;
    const auto tree = p.half_made();
    fs::path mine;
    SECTION("a new file") {
        mine = tree / "notes.txt";
    }
    SECTION("an ignored one") {
        mine = tree / ".env";
    }
    SECTION("an edit") {
        mine = tree / "f1.txt";
    }
    write_file(mine, "found nowhere else\n");

    const auto again = ensure_worktree(p.root, "x", p.git.runner(), p.git.runner());
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().message.contains("was never finished"));
    CHECK(again.error().message.contains(mine.filename().string()));
    CHECK(again.error().fix.contains("worktree remove --force --force"));
    CHECK(slurp(mine) == "found nowhere else\n");
}

TEST_CASE("app: killed at any step of making a worktree, the next open has it whole",
          "[app][worktree]") {
    Pruning p;
    write_file(p.root / ".env", "TOKEN=x\n");
    write_file(p.root / "CLAUDE.md", "## Commands\n```\necho ran > done # setup\n```\n");
    write_file(p.root / ".gitignore", ".env\ndone\n");
    p.git.git(p.root, {"add", "-A"});
    p.git.git(p.root, {"commit", "-q", "-m", "setup"});
    std::size_t at = 0;
    for (bool killed = true; killed; ++at) { // until it is over before that step
        const auto name = std::format("x{}", at);
        std::size_t steps = 0;
        killed = false;
        try {
            const auto run = killed_at(p.git, at, steps);
            const bool opened = ensure_worktree(p.root, name, run, run).has_value();
            REQUIRE(opened); // apart: Catch2 takes what is thrown in it for a failure
        } catch (const Killed&) {
            killed = true;
        }
        const auto wt = ensure_worktree(p.root, name, p.git.runner(), p.git.runner());
        INFO("killed before step " << at);
        INFO((wt ? std::string{} : wt.error().message));
        REQUIRE(wt.has_value());
        CHECK(p.git.git(wt->path, {"status", "--porcelain"}).empty());
        CHECK(slurp(wt->path / ".env") == "TOKEN=x\n");
        CHECK(slurp(wt->path / "done") == "ran\n");
    }
    CHECK(at > 10); // each of them was tried
}

TEST_CASE("app: killed at any step of moving a merged worktree, nothing is lost and its name opens",
          "[app][worktree]") {
    Pruning p;
    std::size_t at = 0;
    for (bool killed = true; killed; ++at) {
        const auto name = std::format("done{}", at);
        const auto done = p.worktree(name);
        const auto head = p.head(done);
        p.land(done);
        std::size_t steps = 0;
        killed = false;
        try {
            const auto run = killed_at(p.git, at, steps);
            const bool pruned = prune_worktrees(p.root, {.base = "origin/main"}, run).has_value();
            CHECK(pruned);
        } catch (const Killed&) {
            killed = true;
        }
        INFO("killed before step " << at);
        CHECK(p.git.git(p.root, {"branch", "--contains", head}).contains("lol/"));
        // Failure first: moved and not renamed yet, the name was dead until the next day's prune
        // ("already used by worktree at …/.trash/…").
        const auto wt = ensure_worktree(p.root, name, p.git.runner(), p.git.runner());
        INFO((wt ? std::string{} : wt.error().message));
        REQUIRE(wt.has_value());
        CHECK(p.git.git(wt->path, {"status", "--porcelain"}).empty());
        CHECK(slurp(wt->path / (name + ".txt")) == name + "\n"); // landed: it is on main as well
        p.git.git(p.root, {"worktree", "remove", "--force", wt->path.string()});
    }
    CHECK(at > 10);
}

TEST_CASE("app: another lol's prune at any step of opening a merged worktree takes nothing away",
          "[app][worktree]") {
    Pruning p;
    for (std::size_t at = 0, steps = 1; steps > at; ++at) {
        const auto name = std::format("done{}", at);
        const auto done = p.worktree(name);
        p.land(done);
        steps = 0;
        const RunCommand run = [&](std::span<const std::string> argv, const fs::path& cwd) {
            if (steps++ == at) {
                CHECK(prune_worktrees(p.root, {.base = "origin/main"}, p.git.runner()).has_value());
            }
            return p.git.runner()(argv, cwd);
        };
        // Failure first: gone while it was looked at, the open failed ("cannot run git").
        const auto wt = ensure_worktree(p.root, name, run, run);
        INFO("pruned before step " << at);
        INFO((wt ? std::string{} : wt.error().message));
        REQUIRE(wt.has_value());
        CHECK(p.git.git(wt->path, {"branch", "--show-current"}) == "lol/" + name + "\n");
        CHECK(slurp(wt->path / (name + ".txt")) == name + "\n");
        p.git.git(p.root, {"worktree", "remove", "--force", wt->path.string()});
    }
}

TEST_CASE("app: worktrees of a repository with an odd path are made, moved and emptied",
          "[app][worktree]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto at = dir.path() / "-a 'b' \"c\"\n$(d) ";
    fs::create_directories(at);
    const auto made = make_repo(git, at, true);
    const auto root = at / "repo "; // failure first: git's answer was trimmed to `repo`
    fs::rename(made, root);
    const auto wt = ensure_worktree(root, "x", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(wt->path == root / ".claude/worktrees/x");
    CHECK(ensure_worktree(wt->path, "x", git.runner(), git.runner()).has_value()); // from inside
    write_file(wt->path / "x.txt", "x\n");
    git.git(wt->path, {"add", "-A"});
    git.git(wt->path, {"commit", "-q", "-m", "x"});
    git.git(root, {"merge", "-q", "--no-ff", "-m", "merge", "lol/x"});
    git.git(root, {"update-ref", "refs/remotes/origin/main", "main"});

    const auto now = std::chrono::system_clock::now() + std::chrono::hours{1};
    const auto moved = prune_worktrees(root, {.now = now}, git.runner());
    REQUIRE(moved.has_value());
    REQUIRE(moved->quarantined.size() == 1);
    const auto emptied = prune_worktrees(root, {.now = now + std::chrono::hours{25}}, git.runner());
    REQUIRE(emptied.has_value());
    CHECK(emptied->emptied == moved->quarantined);
    CHECK_FALSE(fs::exists(moved->quarantined.front()));
}

TEST_CASE("app: worktree names git can make no branch of, or that take the trash's, are refused",
          "[app][worktree]") {
    // `lol/trash` as a branch leaves no room for `lol/trash/<secs>-<name>`: no name would ever be
    // free again.
    CHECK_FALSE(check_worktree_name("trash").has_value());
    CHECK_FALSE(check_worktree_name("fix.").has_value()); // `git check-ref-format`
    CHECK(check_worktree_name("trash-can").has_value());
}

TEST_CASE("app: an .env that is a link to nowhere, or to itself, does not stop a worktree",
          "[app][worktree]") {
    Pruning p;
    write_file(p.root / ".gitignore", ".env*\n");
    p.git.git(p.root, {"add", "-A"});
    p.git.git(p.root, {"commit", "-q", "-m", "ignore"});
    fs::create_symlink(".env.loop", p.root / ".env.loop");
    fs::create_symlink("/nowhere/.env", p.root / ".env.gone");
    write_file(p.root / ".env", "TOKEN=x\n");
    const auto wt = ensure_worktree(p.root, "x", p.git.runner(), p.git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(slurp(wt->path / ".env") == "TOKEN=x\n");

    // Nor one in the worktree: it is there, whatever it leads to.
    fs::remove(wt->path / ".env");
    fs::create_symlink("/nowhere/.env", wt->path / ".env");
    CHECK(ensure_worktree(p.root, "x", p.git.runner(), p.git.runner()).has_value());
    CHECK(fs::is_symlink(wt->path / ".env"));
}

TEST_CASE("app: an .env the disk had no room for is not left half copied", "[app][worktree]") {
    Pruning p;
    const std::string whole = "TOKEN=" + std::string(64UZ * 1024, 'x') + "\n";
    write_file(p.root / ".env", whole);

    // No file of this process grows past 16 KiB from the moment the copy is due.
    struct Full {
        rlimit was{};
        void (*handler)(int) = SIG_DFL;

        Full() {
            REQUIRE(::getrlimit(RLIMIT_FSIZE, &was) == 0);
            handler = ::signal(SIGXFSZ, SIG_IGN); // else the kernel ends the process
        }

        Full(const Full&) = delete;
        Full& operator=(const Full&) = delete;
        Full(Full&&) = delete;
        Full& operator=(Full&&) = delete;

        void fill() const {
            const rlimit small{.rlim_cur = 16UL * 1024, .rlim_max = was.rlim_max};
            REQUIRE(::setrlimit(RLIMIT_FSIZE, &small) == 0);
        }

        ~Full() {
            (void)::setrlimit(RLIMIT_FSIZE, &was);
            (void)::signal(SIGXFSZ, handler);
        }
    };

    {
        const Full disk;
        const RunCommand run = [&](std::span<const std::string> argv, const fs::path& cwd) {
            auto r = p.git.runner()(argv, cwd);
            if (std::ranges::contains(argv, "check-ignore")) {
                disk.fill();
            }
            return r;
        };
        const auto failed = ensure_worktree(p.root, "x", run, run);
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().message.contains("cannot copy .env"));
    }
    // Failure first: 16 KiB of it were there, taken for the worktree's own from then on.
    const auto wt = ensure_worktree(p.root, "x", p.git.runner(), p.git.runner());
    REQUIRE(wt.has_value());
    const bool all_of_it = slurp(wt->path / ".env") == whole;
    CHECK(all_of_it);
}

TEST_CASE("app: a base is never merged into the middle of a rebase or a bisect",
          "[app][worktree]") {
    Pruning p;
    const auto base = p.worktree("base");
    const auto top = p.worktree("top");
    p.git.git(top, {"reset", "-q", "--hard", "lol/base"});
    for (const auto* file : {"one.txt", "two.txt", "three.txt"}) {
        write_file(top / file, "top\n");
        p.git.git(top, {"add", "-A"});
        p.git.git(top, {"commit", "-q", "-m", file});
    }
    const auto merged = p.head(base);
    const auto tip = p.head(top);
    p.git.git(p.root, {"merge", "-q", "--squash", "lol/base"});
    p.git.git(p.root, {"commit", "-q", "-m", "base (#1)"});
    p.git.git(p.root, {"push", "-q", "origin", "main"});

    // Stopped with a clean tree and no MERGE_HEAD: only that no branch is checked out tells.
    SECTION("a rebase stopped at a commit to edit") {
        p.git.git(
            top, {"-c", "sequence.editor=sed -i 2s/^pick/edit/", "rebase", "-q", "-i", "lol/base"});
    }
    SECTION("a bisect") {
        p.git.git(top, {"bisect", "start", "HEAD", "lol/base"});
    }
    const auto at = p.head(top);
    REQUIRE(p.git.git(top, {"branch", "--show-current"}).empty());
    REQUIRE(p.git.git(top, {"status", "--porcelain", "--untracked-files=no"}).empty());

    // Failure first: "origin/main merged in", into a commit no branch holds.
    const auto refused = restack_worktree(top, "main", {.head = merged}, p.git.runner());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("on no branch"));
    CHECK(p.head(top) == at);
    CHECK(p.git.git(top, {"rev-parse", "lol/top"}) == tip + "\n");
}
