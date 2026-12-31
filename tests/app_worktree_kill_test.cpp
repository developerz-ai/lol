// lol or its git killed while a worktree is made, moved or followed: what the next lol makes of it.
#include "lol/app/worktree.hpp"

#include "support/app_fakes.hpp"
#include "support/worktree_fixture.hpp"
#include <sys/resource.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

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

// A repo with a submodule `sub`, and `sub/deep` below it. Git can be killed as it writes the second
// file of either, or as it clones.
struct WithSubmodules : Pruning {
    fs::path tree = root / ".claude/worktrees/x";
    fs::path git_dir = root / ".git/worktrees/x";

    WithSubmodules() {
        config({});
        const auto deep = repo("deep", "inner");
        const auto sub = repo("sub", "outer");
        git.git(sub, {"submodule", "add", "-q", deep.string(), "deep"});
        git.git(sub, {"commit", "-q", "-m", "deep"});
        git.git(root, {"submodule", "add", "-q", sub.string(), "sub"});
        git.git(root, {"commit", "-q", "-m", "sub"});
    }

    // Git's config, the user's own: every repository reads it.
    void config(const std::string& more) const {
        write_file(dir.path() / ".gitconfig", "[protocol \"file\"]\n\tallow = always\n" + more);
    }

    // The process group goes at once, as with a kill -9 of all lol started.
    static std::string killed_in(std::string_view filter) {
        return std::format("[filter \"{}\"]\n\tsmudge = kill -9 0\n\tclean = cat\n", filter);
    }

    [[nodiscard]] std::string killed_cloning() const {
        return std::format(
            "[url \"ssh://x/\"]\n\tinsteadOf = {}/\n[core]\n\tsshCommand = kill -9 0; "
            "true\n",
            dir.path().string());
    }

    std::expected<Worktree, Error> open() {
        return ensure_worktree(root, "x", git.runner(), git.runner());
    }

    // The worktree without its submodules: lol was killed before it had begun with them.
    void none_yet() {
        const RunCommand dies = [](std::span<const std::string>,
                                   const fs::path&) -> std::expected<CommandResult, std::string> {
            throw Killed{};
        };
        CHECK_THROWS_AS(ensure_worktree(root, "x", git.runner(), dies).has_value(), Killed);
        REQUIRE(fs::is_empty(tree / "sub"));
    }

    // Whole, and as an older lol left it, which set no mark.
    void unmarked() {
        REQUIRE(open().has_value());
        REQUIRE(fs::remove(git_dir / "lol-submodules-done"));
    }

    // The submodule `name` of `in` as `git clone X name && git submodule add X name` leaves it: its
    // git dir is a directory in it, and none is below the git dir of `in`.
    void embed(const fs::path& in, const std::string& name) {
        git.git(in, {"submodule", "deinit", "-q", "-f", name});
        const auto its = git.git(in, {"rev-parse", "--path-format=absolute", "--git-dir"});
        fs::remove_all(fs::path{its.substr(0, its.find('\n'))} / "modules");
        git.git(in, {"clone", "-q", (dir.path() / name).string(), name});
        REQUIRE(fs::is_directory(in / name / ".git"));
    }

    void check_whole() {
        for (const auto* file : {"sub/1.txt", "sub/2.txt", "sub/deep/1.txt", "sub/deep/2.txt"}) {
            INFO(file);
            CHECK(slurp(tree / file) == "one of three\n");
        }
        CHECK(git.git(tree, {"status", "--porcelain", "--ignore-submodules=none"}).empty());
        CHECK(git.git(tree / "sub", {"status", "--porcelain"}).empty());
        CHECK(git.git(tree / "sub/deep", {"status", "--porcelain"}).empty());
    }

private:
    fs::path repo(const std::string& name, std::string_view filter) {
        const auto at = dir.path() / name;
        fs::create_directories(at);
        git.git(at, {"init", "-q", "-b", "main"});
        write_file(at / ".gitattributes", std::format("2.txt filter={}\n", filter));
        for (int i = 1; i <= 3; ++i) {
            write_file(at / std::format("{}.txt", i), "one of three\n");
        }
        git.git(at, {"add", "-A"});
        git.git(at, {"commit", "-q", "-m", name});
        return at;
    }
};

} // namespace

TEST_CASE("app: a checkout that git was killed in is made anew, never worked in as it is",
          "[app][worktree]") {
    SlowCheckout p;
    if (GENERATE(false, true)) {
        p.sign(); // failure first: the signature was taken for another commit HEAD had been on
    }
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

TEST_CASE("app: killed at a worktree's submodules, the next open has them whole, once",
          "[app][worktree]") {
    WithSubmodules p;
    // Failure first, each of them: the worktree was given out as it was, `sub` empty or every file
    // of it staged as deleted, and nobody was told.
    SECTION("before the first") {
        p.none_yet();
    }
    SECTION("as one was cloned") {
        p.config(p.killed_cloning());
        CHECK_FALSE(p.open().has_value());
    }
    SECTION("as one was checked out") {
        p.config(WithSubmodules::killed_in("outer"));
        CHECK_FALSE(p.open().has_value());
        REQUIRE(fs::exists(p.tree / "sub/1.txt"));
        REQUIRE_FALSE(fs::exists(p.tree / "sub/3.txt"));
    }
    SECTION("as one below it was") {
        p.config(WithSubmodules::killed_in("inner"));
        CHECK_FALSE(p.open().has_value());
        REQUIRE(fs::exists(p.tree / "sub/3.txt"));
        REQUIRE(fs::exists(p.tree / "sub/deep/1.txt"));
        REQUIRE_FALSE(fs::exists(p.tree / "sub/deep/3.txt"));
    }
    p.config({});
    const auto next = p.open();
    INFO((next ? std::string{} : next.error().message));
    REQUIRE(next.has_value());
    CHECK_FALSE(next->created);
    p.check_whole();

    // From here on they are the user's: one they put away stays away.
    p.git.git(p.tree, {"submodule", "deinit", "-q", "-f", "sub"});
    REQUIRE(p.open().has_value());
    CHECK(fs::is_empty(p.tree / "sub"));
}

TEST_CASE("app: a submodule that is there is never touched for one that is missing below it",
          "[app][worktree]") {
    // A worktree of an older lol: no mark, `sub` is there with a commit of a worker's in it that is
    // on no branch, and `sub/deep` never came.
    WithSubmodules p;
    p.unmarked();
    const auto sub = p.tree / "sub";
    p.git.git(sub, {"submodule", "deinit", "-q", "-f", "deep"});
    p.git.git(sub, {"checkout", "-q", "--detach"});
    write_file(sub / "1.txt", "the worker's\n");
    p.git.git(sub, {"commit", "-q", "-am", "work"});
    const auto work = p.git.git(sub, {"rev-parse", "HEAD"});

    SECTION("it comes") {
    }
    SECTION("it does not, and the fix leaves the other alone too") {
        p.config(WithSubmodules::killed_in("inner"));
        const auto failed = p.open();
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().fix == std::format("git -C {} submodule update --init --recursive -- "
                                                "deep",
                                                sub.string()));
        p.config({});
    }
    // Failure first: `sub` itself was updated, back to the commit its superproject has.
    const auto next = p.open();
    INFO((next ? std::string{} : next.error().message));
    REQUIRE(next.has_value());
    CHECK(p.git.git(sub, {"rev-parse", "HEAD"}) == work);
    CHECK(slurp(sub / "1.txt") == "the worker's\n");
    CHECK(slurp(sub / "deep/2.txt") == "one of three\n");
}

TEST_CASE("app: a submodule that lost its index keeps every commit made in it", "[app][worktree]") {
    // Its files are as its superproject has them, so it looks like one git was killed in.
    WithSubmodules p;
    p.unmarked();
    const auto deep = p.tree / "sub/deep";
    const auto pinned = p.git.git(deep, {"rev-parse", "HEAD"});
    p.git.git(deep, {"checkout", "-q", "-b", "work"});
    write_file(deep / "1.txt", "the worker's\n");
    p.git.git(deep, {"commit", "-q", "-am", "work"});
    const auto work = p.git.git(deep, {"rev-parse", "HEAD"});
    const auto index = p.git_dir / "modules/sub/modules/deep/index";

    // Failure first, both: its git dir was deleted, and the only copy of the commit with it.
    SECTION("on a branch: made anew around it") {
        p.git.git(deep, {"checkout", "-q", "--detach", "HEAD~"});
        REQUIRE(fs::remove(index));
        const auto next = p.open();
        INFO((next ? std::string{} : next.error().message));
        REQUIRE(next.has_value());
        CHECK(p.git.git(deep, {"rev-parse", "HEAD"}) == pinned);
        p.check_whole();
    }
    SECTION("in the reflog of HEAD alone, no ref left: kept with it") {
        p.git.git(deep, {"checkout", "-q", "--detach", "HEAD~"});
        const auto git_dir = index.parent_path();
        fs::remove(git_dir / "packed-refs");
        for (const auto* refs : {"refs/heads", "refs/remotes"}) {
            REQUIRE(fs::remove_all(git_dir / refs) > 0);
        }
        REQUIRE(p.git.git(deep, {"for-each-ref"}).empty());
        REQUIRE(fs::remove(index));
        const auto next = p.open();
        INFO((next ? std::string{} : next.error().message));
        REQUIRE(next.has_value());
        CHECK(p.git.git(deep, {"log", "-g", "--format=%H", "HEAD"}).contains(work));
        p.check_whole();
    }
    SECTION("on none: refused, and the fix brings the index back") {
        p.git.git(deep, {"checkout", "-q", "--detach"});
        p.git.git(deep, {"branch", "-q", "-D", "work"});
        write_file(deep / "1.txt", "one of three\n");
        REQUIRE(fs::remove(index));
        const auto next = p.open();
        REQUIRE_FALSE(next.has_value());
        CHECK(next.error().message.contains(work.substr(0, 12)));
        CHECK(next.error().fix == std::format("git -C {} reset", deep.string()));
        p.git.git(deep, {"reset", "-q"});
        REQUIRE(p.open().has_value());
        CHECK(p.git.git(deep, {"rev-parse", "HEAD"}) == work);
    }
    CHECK(p.git.git(deep, {"cat-file", "-t", work.substr(0, 40)}) == "commit\n");
}

TEST_CASE("app: a worktree that lost its index keeps the commits that only its reflog has",
          "[app][worktree]") {
    Pruning p;
    const auto open = [&p] { return ensure_worktree(p.root, "x", p.git.runner(), p.git.runner()); };
    REQUIRE(open().has_value());
    const auto tree = p.root / ".claude/worktrees/x";
    p.git.git(tree, {"checkout", "-q", "--detach"});
    p.git.git(tree, {"commit", "-q", "--allow-empty", "-m", "a try"});
    const auto work = p.git.git(tree, {"rev-parse", "HEAD"});
    p.git.git(tree, {"checkout", "-q", "lol/x"});
    REQUIRE(fs::remove(p.root / ".git/worktrees/x/index"));
    // Failure first: its files are as committed, so it was made anew, its reflog too.
    const auto next = open();
    REQUIRE_FALSE(next.has_value());
    CHECK(next.error().message.contains(tree.string() + " has lost its index"));
    CHECK(next.error().fix == std::format("git -C {} reset", tree.string()));
    p.git.git(tree, {"reset", "-q"});
    CHECK(open().has_value());
    CHECK(p.git.git(tree, {"log", "-g", "--format=%H", "HEAD"}).contains(work));
}

TEST_CASE("app: a checkout with submodules in it was finished once, whatever became of its index",
          "[app][worktree]") {
    // Failure first, both: it was taken away as half made, and what stood in its submodules, which
    // nobody had looked at, with it.
    WithSubmodules p;
    p.unmarked();
    const bool itself = GENERATE(true, false); // the worktree, or `sub` in it
    const auto at = itself ? p.tree : p.tree / "sub";
    const auto git_dir = itself ? p.git_dir : p.git_dir / "modules/sub";
    const auto mine = p.tree / "sub/deep/1.txt";
    write_file(mine, "found nowhere else\n");
    REQUIRE(fs::remove(git_dir / "index"));
    const auto next = p.open();
    REQUIRE_FALSE(next.has_value());
    CHECK(next.error().message.contains(at.string() + " has lost its index"));
    CHECK(next.error().fix == std::format("git -C {} reset", at.string()));
    REQUIRE(fs::exists(mine));
    CHECK(slurp(mine) == "found nowhere else\n");
    p.git.git(at, {"reset", "-q"});
    CHECK(p.open().has_value());
    CHECK(slurp(mine) == "found nowhere else\n");
}

TEST_CASE("app: no repository in a checkout is taken away with it, wherever its git dir is",
          "[app][worktree]") {
    WithSubmodules p;
    p.unmarked();
    const auto sub = p.tree / "sub";
    const auto deep = sub / "deep";
    fs::path at;   // what lost its index
    fs::path mine; // where the only copy of a commit is
    SECTION("a submodule's own, in it") {
        p.embed(sub, "deep");
        at = mine = deep;
    }
    SECTION("of a submodule of the worktree") {
        p.embed(p.tree, "sub");
        at = p.tree;
        mine = sub;
    }
    SECTION("of a submodule of a submodule") {
        p.embed(sub, "deep");
        at = sub;
        mine = deep;
    }
    SECTION("a submodule's, which another worktree of it works with") {
        at = deep;
        mine = p.dir.path() / "beside";
        p.git.git(deep, {"worktree", "add", "-q", "--detach", mine.string()});
    }
    if (mine != p.dir.path() / "beside") {
        p.git.git(mine, {"checkout", "-q", "-b", "work"});
    }
    p.git.git(mine, {"commit", "-q", "--allow-empty", "-m", "work"});
    const auto work = p.git.git(mine, {"rev-parse", "HEAD"});
    const auto index =
        p.git.git(at, {"rev-parse", "--path-format=absolute", "--git-path", "index"});
    REQUIRE(fs::remove(index.substr(0, index.find('\n'))));

    // Failure first: the first three were deleted, the commit with them.
    const auto next = p.open();
    REQUIRE_FALSE(next.has_value());
    CHECK(next.error().message.contains(at.string() + " has lost its index"));
    CHECK(next.error().fix == std::format("git -C {} reset", at.string()));
    REQUIRE(fs::exists(mine / ".git"));
    CHECK(p.git.git(mine, {"rev-parse", "HEAD"}) == work);
    p.git.git(at, {"reset", "-q"});
    const auto mended = p.open();
    INFO((mended ? std::string{} : mended.error().message));
    CHECK(mended.has_value());
    CHECK(p.git.git(mine, {"rev-parse", "HEAD"}) == work);
}

TEST_CASE("app: what git says beside its answer is no failure", "[app][worktree]") {
    WithSubmodules p;
    p.none_yet();
    // GIT_TRACE, an LD_PRELOAD that is gone: a line on stderr from every command.
    const RunCommand noisy = [&p](std::span<const std::string> argv, const fs::path& cwd) {
        auto r = p.git.runner()(argv, cwd);
        if (r) {
            r->err.add("trace: built-in: git\n");
        }
        return r;
    };
    if (GENERATE(false, true)) { // a .gitmodules that names none
        write_file(p.tree / ".gitmodules", "");
    }
    // Failure first: no worktree with submodules opened again.
    const auto next = ensure_worktree(p.root, "x", noisy, p.git.runner());
    INFO((next ? std::string{} : next.error().message));
    CHECK(next.has_value());
}

TEST_CASE("app: what git cannot say of the submodules is never taken for none", "[app][worktree]") {
    WithSubmodules p;
    p.none_yet();
    auto run = p.git.runner();
    fs::path broken;
    SECTION("its index is corrupt") {
        broken = p.git_dir / "index";
    }
    SECTION(".gitmodules is") {
        broken = p.tree / ".gitmodules";
    }
    SECTION("lol may not read it") {
        fs::permissions(p.tree / ".gitmodules", fs::perms::none);
        if (std::ifstream{p.tree / ".gitmodules"}) {
            SKIP("root reads every file");
        }
    }
    SECTION("the list was cut short") {
        run = [&p](std::span<const std::string> argv, const fs::path& cwd) {
            auto r = p.git.runner()(argv, cwd);
            if (r && std::ranges::contains(argv, "ls-files")) {
                r->out.clear();
                r->truncated = true;
            }
            return r;
        };
    }
    SECTION("one is there that git cannot read") {
        write_file(p.tree / "sub/.git", "gitdir: nowhere\n");
    }
    const auto was = broken.empty() ? std::string{} : slurp(broken);
    if (!broken.empty()) {
        write_file(broken, "[submodule \"sub\"\n");
    }
    // Failure first, each: "done" for good, the submodules empty, and nobody was told.
    const auto next = ensure_worktree(p.root, "x", run, p.git.runner());
    CHECK_FALSE(next.has_value());
    CHECK_FALSE(fs::exists(p.git_dir / "lol-submodules-done"));
    if (!broken.empty()) {
        write_file(broken, was);
    }
    std::error_code ec;
    fs::remove(p.tree / "sub/.git", ec);
    fs::permissions(p.tree / ".gitmodules", fs::perms::owner_read | fs::perms::owner_write);
    const auto mended = p.open();
    INFO((mended ? std::string{} : mended.error().message));
    REQUIRE(mended.has_value());
    p.check_whole();
}

TEST_CASE("app: the lock of a git killed as it wrote a submodule's config goes, a live one's stays",
          "[app][worktree]") {
    // Failure first: each open ended with git's `could not lock config file`, until somebody
    // deleted it.
    WithSubmodules p;
    p.config(WithSubmodules::killed_in("outer"));
    CHECK_FALSE(p.open().has_value());
    p.config({});
    const auto lock = p.git_dir / "modules/sub/config.lock";
    write_file(lock, "[core]\n");
    const auto long_ago = std::chrono::system_clock::now() - std::chrono::hours{1};

    std::string why;
    SECTION("long ago") {
        write_time(lock, long_ago);
    }
    SECTION("just now") {
        why = "it was written just now";
    }
    SECTION("long ago, with somebody at work there") {
        write_time(lock, long_ago);
        why = "a process is running in the worktree";
    }
    std::expected<Worktree, Error> next;
    {
        const Back back;
        if (why.starts_with("a process")) {
            fs::current_path(p.tree);
        }
        next = p.open();
    }
    INFO((next ? std::string{} : next.error().message));
    CHECK(next.has_value() == why.empty());
    CHECK(fs::exists(lock) != why.empty());
    if (why.empty()) {
        p.check_whole();
        CHECK(slurp(p.git_dir / "lol-set-aside/config.lock.1") == "[core]\n"); // not deleted
    } else {
        CHECK(next.error().message.contains(
            std::format("lol leaves {} as it is: {}", lock.string(), why)));
    }
}

TEST_CASE("app: a hook of somebody's in the git dir of an unfinished submodule is never deleted",
          "[app][worktree]") {
    // Failure first: it went with the git dir, which was looked at by the names on its top only.
    WithSubmodules p;
    const auto its = p.git_dir / "modules/sub";
    SECTION("killed as it was cloned: made anew beside it") {
        p.config(p.killed_cloning());
        CHECK_FALSE(p.open().has_value());
        p.config({});
        write_file(its / "hooks/post-checkout", "mine\n");
        const auto next = p.open();
        INFO((next ? std::string{} : next.error().message));
        REQUIRE(next.has_value());
        p.check_whole();
        CHECK(slurp(p.git_dir / "lol-set-aside/sub.1/hooks/post-checkout") == "mine\n");
    }
    SECTION("killed before it had its objects: refused") {
        p.none_yet();
        write_file(p.tree / "sub/.git", "gitdir: ../../../../.git/worktrees/x/modules/sub\n");
        write_file(its / "HEAD", "ref: refs/heads/main\n");
        write_file(its / "config", "[core]\n");
        write_file(its / "hooks/post-checkout", "mine\n");
        write_time(its / "HEAD", std::chrono::system_clock::now() - std::chrono::hours{1});
        const auto next = p.open();
        REQUIRE_FALSE(next.has_value());
        CHECK(next.error().message.contains("git cannot read the submodule"));
        CHECK(slurp(its / "hooks/post-checkout") == "mine\n");
    }
    SECTION("somebody's own `git init` there: refused") {
        p.none_yet();
        p.git.git(p.tree / "sub", {"init", "-q"});
        write_file(p.tree / "sub/.git/hooks/post-checkout", "mine\n");
        CHECK_FALSE(p.open().has_value());
        CHECK(slurp(p.tree / "sub/.git/hooks/post-checkout") == "mine\n");
    }
}

TEST_CASE("app: a submodule whose name is inside a half made one's keeps its commits",
          "[app][worktree]") {
    // Git keeps the git dir of `lib/foo` in the one of `lib`, as long as that is none yet: there
    // was no other copy of what is committed in it. Failure first: it went with the rest of `lib`.
    WithSubmodules p;
    const std::string name = GENERATE("lib/foo", "lib/refs/x"); // beside what git writes, and in it
    const bool objects = GENERATE(false, true); // `lib` was killed before it had any, or after
    INFO(name << (objects ? ", with objects" : ""));
    const auto url = (p.dir.path() / "deep").string();
    const auto pinned = p.head(url);
    write_file(p.root / ".gitmodules",
               slurp(p.root / ".gitmodules") +
                   std::format("[submodule \"lib\"]\n\tpath = a\n\turl = {0}\n"
                               "[submodule \"{1}\"]\n\tpath = b\n\turl = {0}\n",
                               url,
                               name));
    p.git.git(p.root, {"add", ".gitmodules"});
    for (const std::string path : {"a", "b"}) { // `git submodule add` refuses such names
        p.git.git(p.root,
                  {"update-index", "--add", "--cacheinfo", "160000," + pinned + "," + path});
    }
    p.git.git(p.root, {"commit", "-q", "-m", "names"});
    p.none_yet();

    const auto lib = p.git_dir / "modules/lib";
    p.git.git(p.tree, {"init", "-q", "--bare", lib.string()});
    fs::remove_all(lib / "objects");
    write_file(p.tree / "a/.git", "gitdir: ../../../../.git/worktrees/x/modules/lib\n");
    write_time(lib / "HEAD", std::chrono::system_clock::now() - std::chrono::hours{1});
    p.git.git(p.tree, {"submodule", "--quiet", "update", "--init", "b"});
    REQUIRE(fs::exists(p.git_dir / "modules" / name / "objects"));
    write_file(p.tree / "b/1.txt", "mine\n");
    p.git.git(p.tree / "b", {"commit", "-q", "-am", "mine"});
    const auto mine = p.head(p.tree / "b");
    if (objects) {
        fs::create_directories(lib / "objects");
        write_file(p.tree / "a/notes.txt", "mine\n");
    }
    const auto all_there = [&] {
        REQUIRE(fs::exists(p.git_dir / "modules" / name / "HEAD"));
        CHECK(p.head(p.tree / "b") == mine);
        CHECK(p.git.git(p.tree / "b", {"show", "HEAD:1.txt"}) == "mine\n");
    };

    const auto next = p.open();
    REQUIRE_FALSE(next.has_value());
    CHECK(fs::exists(lib / "HEAD")); // refused before anything went
    all_there();
    if (objects) { // nor does the fix take it: it named the whole git dir when a file was beside it
        CHECK(next.error().fix.ends_with("then: rm -rf " + (p.tree / "a").string()));
    }

    p.git.git(p.tree,
              {"config", "-f", ".gitmodules", "--rename-section", "submodule.lib", "submodule.a"});
    fs::remove_all(p.tree / "a");
    const auto fixed = p.open();
    INFO((fixed ? std::string{} : fixed.error().message));
    REQUIRE(fixed.has_value());
    CHECK(slurp(p.tree / "a/1.txt") == "one of three\n");
    all_there();
}

TEST_CASE("app: a half made submodule with something of somebody's in it is refused, and stays",
          "[app][worktree]") {
    WithSubmodules p;
    std::string mine = "sub/notes.txt";
    // Its git dir may hold what nobody else has: the fix leaves it, but for the lock of the dead
    // git.
    bool cloned = true;
    SECTION("cloned, and its files on their way") {
        p.config(WithSubmodules::killed_in("outer"));
    }
    SECTION("an edit there") {
        p.config(WithSubmodules::killed_in("outer"));
        mine = "sub/1.txt";
    }
    SECTION("on its way here") {
        p.config(p.killed_cloning());
        cloned = false;
    }
    CHECK_FALSE(p.open().has_value());
    p.config({});
    write_file(p.tree / mine, "found nowhere else\n");
    std::string fix;
    for (int i = 0; i < 2; ++i) {
        const auto next = p.open();
        REQUIRE_FALSE(next.has_value());
        CHECK(next.error().message.contains(fs::path{mine}.filename().string() +
                                            " in it is not as committed"));
        fix = next.error().fix;
        CHECK(fix.contains("rm -rf " + (p.tree / "sub").string() + " "));
        CHECK(fix.ends_with(cloned ? "modules/sub/index.lock" : "modules/sub"));
        CHECK(slurp(p.tree / mine) == "found nowhere else\n");
    }
    const auto then = fix.find("rm -rf ");
    REQUIRE(then != std::string::npos);
    REQUIRE(
        p.git.runner()(std::array{std::string{"sh"}, std::string{"-c"}, fix.substr(then)}, p.root)
            .has_value());
    REQUIRE(p.open().has_value());
    p.check_whole();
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
