// Merged worktrees moved out of the way, and following a merged base.
#include "lol/app/worktree.hpp"

#include "support/app_fakes.hpp"
#include "support/tools_fakes.hpp"
#include "support/worktree_fixture.hpp"
#include <fcntl.h>
#include <sys/file.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::app;
using namespace lol::app::test;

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

TEST_CASE("app: a merged worktree holding only build output goes to the trash, whole for a day",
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
    // A squash merge, of two commits: neither is on main, and main has changed the line since.
    // Failure first: "not merged into origin/main", for each PR lol ever landed.
    const auto squashed = p.worktree("squashed");
    write_file(squashed / "more.txt", "more\n");
    p.git.git(squashed, {"add", "-A"});
    p.git.git(squashed, {"commit", "-q", "-m", "more"});
    p.squash(squashed);
    write_file(p.root / "more.txt", "changed since\n");
    p.git.git(p.root, {"commit", "-q", "-am", "later"});
    p.git.git(p.root, {"update-ref", "refs/remotes/origin/main", "main"});

    const auto first = p.prune();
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

    // For a day it can be taken back as it was (app_worktree_trash_test.cpp has what comes then).
    const auto again = p.prune();
    CHECK(again.quarantined.empty());
    CHECK(again.emptied.empty());
    REQUIRE(again.kept.size() == 2);
    for (const auto& [path, why] : again.kept) {
        CHECK(std::filesystem::exists(path));
        CHECK(why == "it came to the trash less than a day ago");
    }
}

TEST_CASE("app: what begins in a worktree while it is looked at keeps it in place",
          "[app][worktree]") {
    namespace fs = std::filesystem;
    Pruning p;
    const auto done = p.worktree("done");
    CHECK(fs::exists(p.worktree("side"))); // a branch to merge
    p.land(done);
    std::string kept;
    std::function<void()> begin;
    SECTION("a commit") {
        begin = [&] {
            write_file(done / "more.txt", "more\n");
            p.git.git(done, {"add", "-A"});
            p.git.git(done, {"commit", "-q", "-m", "more"});
        };
        kept = "a commit was made in it just now";
    }
    SECTION("a merge that leaves its status clean") {
        begin = [&] { p.git.git(done, {"merge", "-q", "--no-commit", "-s", "ours", "lol/side"}); };
        kept = "a merge is open in it";
    }
    SECTION("a shell") {
        begin = [&] { fs::current_path(done); };
        kept = "a process is running inside it";
    }

    const Back back;

    const RunCommand racing = [&](std::span<const std::string> argv, const fs::path& cwd) {
        auto r = p.git.runner()(argv, cwd);
        if (begin && cwd == done && std::ranges::contains(argv, "--ignored")) { // the last look
            std::exchange(begin, {})();
        }
        return r;
    };
    const auto r = prune_worktrees(p.root, {.base = "origin/main"}, racing);
    REQUIRE(r.has_value());
    REQUIRE_FALSE(begin);
    CHECK(p.kept_why(*r, done) == kept);
    CHECK(fs::exists(done / "done.txt"));
}

TEST_CASE("app: a name is free again although lol was killed while it moved its worktree",
          "[app][worktree]") {
    Pruning p;
    const auto done = p.worktree("done");
    p.land(done);
    // Moved, but its branch not renamed yet.
    const auto trash = p.root / ".claude/worktrees/.trash";
    std::filesystem::create_directories(trash);
    p.git.git(p.root, {"worktree", "move", done.string(), (trash / "123-done").string()});
    (void)p.prune();
    CHECK(p.git.git(trash / "123-done", {"branch", "--show-current"}) == "lol/trash/123-done\n");
    CHECK(ensure_worktree(p.root, "done", p.git.runner(), p.git.runner()).has_value());
}

TEST_CASE("app: a commit made while a prune looks around keeps its worktree", "[app][worktree]") {
    Pruning p;
    const auto done = p.worktree("done");
    p.land(done);
    bool committed = false;
    const RunCommand racing = [&](std::span<const std::string> argv,
                                  const std::filesystem::path& cwd) {
        auto r = p.git.runner()(argv, cwd);
        if (!committed && std::ranges::contains(argv, "list")) { // its head as it was is read
            committed = true;
            write_file(done / "more.txt", "more\n");
            p.git.git(done, {"add", "-A"});
            p.git.git(done, {"commit", "-q", "-m", "more"});
        }
        return r;
    };
    const auto r = prune_worktrees(p.root, {.base = "origin/main"}, racing);
    REQUIRE(r.has_value());
    REQUIRE(committed);
    CHECK(p.kept_why(*r, done) == "lol/done is not merged into origin/main");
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

TEST_CASE("app: a commit on no branch, and a file git was told to ignore changes of, keep a "
          "worktree",
          "[app][worktree]") {
    Pruning p;
    const auto stray = p.worktree("stray");
    p.git.git(stray, {"checkout", "-q", "--detach"});
    write_file(stray / "idea.txt", "an experiment\n");
    p.git.git(stray, {"add", "-A"});
    p.git.git(stray, {"commit", "-q", "-m", "idea"});
    const auto idea = p.head(stray);
    p.git.git(stray, {"checkout", "-q", "lol/stray"}); // git: "leaving 1 commit behind"
    p.land(stray);
    const auto local = p.worktree("local");
    p.land(local);
    p.git.git(local, {"update-index", "--assume-unchanged", "local.txt"});
    write_file(local / "local.txt", "my own settings\n");
    const auto amended = p.worktree("amended"); // replaced on purpose, on its branch: no stray
    p.git.git(amended, {"commit", "-q", "--amend", "-m", "better"});
    p.land(amended);

    const auto r = p.prune();
    CHECK(p.kept_why(r, stray) ==
          std::format("commit {} is on no branch: only this worktree's history has it",
                      idea.substr(0, 12)));
    CHECK(p.kept_why(r, local) ==
          "local.txt would be lost: git was told not to look at it (assume-unchanged)");
    INFO(p.kept_why(r, amended));
    CHECK(listed(r, amended));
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
    const auto dirty = restack_worktree(top, "main", {.head = merged_head}, p.git.runner());
    REQUIRE_FALSE(dirty.has_value());
    CHECK(dirty.error().message.contains("uncommitted"));
    p.git.git(top, {"checkout", "-q", "--", "top.txt"});

    CHECK(restack_worktree(base, "main", {.head = merged_head}, p.git.runner()) ==
          Restacked::not_stacked);
    const auto done = restack_worktree(top, "main", {.head = merged_head}, p.git.runner());
    INFO((done ? std::string{} : done.error().message));
    REQUIRE(done == Restacked::merged);
    // No history rewritten (no force-push), and the PR's diff against main is its own change.
    CHECK(p.git.git(top, {"merge-base", "--is-ancestor", "origin/main", "HEAD"}).empty());
    CHECK(p.git.git(top, {"diff", "--name-only", "origin/main", "HEAD"}) == "top.txt\n");
}

namespace {

// A PR `lol/base` that got a second commit after `top` was cut from its first, then landed as one
// squashed commit; `top` has one of its own.
struct Stack {
    Pruning p;
    std::filesystem::path base = p.worktree("base");
    std::filesystem::path top = p.worktree("top");
    std::string head; // base's as it merged

    explicit Stack(const std::string& own_file) {
        p.git.git(top, {"reset", "-q", "--hard", "lol/base"});
        commit(top, own_file, "top\n");
        commit(base, "base.txt", "after the review\n"); // the very line `top` has the old one of
        head = p.head(base);
        p.git.git(p.root, {"merge", "-q", "--squash", "lol/base"});
        p.git.git(p.root, {"commit", "-q", "-m", "base (#1)"});
        p.git.git(p.root, {"push", "-q", "origin", "main"});
    }

    void
    commit(const std::filesystem::path& tree, const std::string& file, const std::string& text) {
        write_file(tree / file, text);
        p.git.git(tree, {"add", "-A"});
        p.git.git(tree, {"commit", "-q", "-m", file});
    }
};

} // namespace

TEST_CASE("app: a branch stacked on an earlier head of a merged PR follows it", "[app][worktree]") {
    Stack s("top.txt");
    auto& git = s.p.git;
    const auto before = s.p.head(s.top);
    // Failure first: it was "not stacked", and its PR kept the old line of base.txt in its diff.
    const auto done = restack_worktree(s.top, "main", {.head = s.head}, git.runner());
    INFO((done ? std::string{} : done.error().message));
    REQUIRE(done == Restacked::merged);
    CHECK(git.git(s.top, {"diff", "--name-only", "origin/main", "HEAD"}) == "top.txt\n");
    CHECK(slurp(s.top / "base.txt") == "after the review\n");
    CHECK(git.git(s.top, {"merge-base", "--is-ancestor", before, "HEAD"}).empty()); // no rewrite
}

TEST_CASE("app: a stack that conflicts with what its base became is left as it was, files named",
          "[app][worktree]") {
    Stack s("base.txt"); // both changed the same line
    const auto before = s.p.head(s.top);
    const auto done = restack_worktree(s.top, "main", {.head = s.head}, s.p.git.runner());
    REQUIRE_FALSE(done.has_value());
    CHECK(done.error().message.ends_with(" in base.txt: left as it was"));
    CHECK(
        done.error().fix.ends_with(std::format("merge {}, then refs/remotes/origin/main", s.head)));
    CHECK(s.p.head(s.top) == before);
    CHECK(slurp(s.top / "base.txt") == "top\n");
    CHECK(s.p.git.git(s.top, {"status", "--porcelain"}).empty());
}

TEST_CASE("app: a PR head the forge moved itself is fetched to follow it", "[app][worktree]") {
    Stack s("top.txt");
    auto& git = s.p.git;
    // Its last commit was made on the remote (an "update branch" button), never here.
    const auto forge = s.p.dir.path() / "forge";
    git.git(s.p.dir.path(),
            {"clone", "-q", (s.p.dir.path() / "origin.git").string(), forge.string()});
    git.git(forge, {"checkout", "-q", "-b", "lol/base"});
    s.commit(forge, "forge.txt", "made there\n");
    git.git(forge, {"push", "-q", "origin", "lol/base"});
    git.git(forge, {"checkout", "-q", "main"});
    git.git(forge, {"merge", "-q", "--squash", "lol/base"});
    git.git(forge, {"commit", "-q", "-m", "base, again (#2)"});
    git.git(forge, {"push", "-q", "origin", "main"});
    const auto head = git.git(forge, {"rev-parse", "lol/base"}).substr(0, 40);
    // `next` was cut from main before that PR's last commit, and holds none of its own commits.
    const auto next = s.p.worktree("next");
    CHECK(restack_worktree(next, "main", {.head = head}, git.runner()) == Restacked::not_stacked);
    CHECK(git.git(next, {"cat-file", "-t", head}) == "commit\n");
    // A head nobody has: nothing is known to be built on it.
    CHECK(restack_worktree(next, "main", {.head = std::string(40, 'a')}, git.runner()) ==
          Restacked::not_stacked);
}

TEST_CASE("app: branches that share only the base, or a PR that landed before, are no stack",
          "[app][worktree]") {
    Stack s("top.txt"); // #1 landed; `top` followed it
    auto& git = s.p.git;
    const auto beside = s.p.worktree("beside"); // cut from the first head of #1, as `top` was
    git.git(beside, {"reset", "-q", "--hard", "lol/top"});
    s.commit(beside, "beside.txt", "beside\n");
    git.git(s.top, {"reset", "-q", "--hard", "lol/base"});
    s.commit(s.top, "own.txt", "own\n");
    git.git(beside, {"reset", "-q", "--hard", "lol/base"});
    s.commit(beside, "beside.txt", "beside\n");
    const auto merged = s.p.head(s.top);
    git.git(s.p.root, {"merge", "-q", "--no-ff", "-m", "top (#2)", "lol/top"});
    git.git(s.p.root, {"push", "-q", "origin", "main"});

    // `beside` shares #1's commits with #2, and #1 landed before: a merge of main into it would
    // cost its PR a CI run for nothing.
    const auto before = s.p.head(beside);
    CHECK(restack_worktree(
              beside, "main", {.head = merged, .landed_before = {s.head}}, git.runner()) ==
          Restacked::not_stacked);
    // One cut from main once #2 was in it (a merge commit) has #2's commits by that alone: told it
    // was merged into, its worker pushed for nothing.
    const auto plain = s.p.worktree("plain");
    CHECK(restack_worktree(plain, "main", {.head = merged}, git.runner()) ==
          Restacked::not_stacked);
    s.commit(s.p.root, "later.txt", "main goes on\n");
    git.git(s.p.root, {"push", "-q", "origin", "main"});
    CHECK(restack_worktree(plain, "main", {.head = merged}, git.runner()) ==
          Restacked::not_stacked);
    CHECK(s.p.head(beside) == before);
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

    const auto refused = restack_worktree(top, "main", {.head = merged_head}, p.git.runner());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored out where main now tracks a file"));
    CHECK(slurp(top / "out/settings.json") == "the stack's own, ignored\n");
}

TEST_CASE("app: a file that git moves into a renamed directory is not merged over an ignored one",
          "[app][worktree]") {
    Pruning p;
    auto& git = p.git;
    git.git(p.root, {"config", "merge.directoryRenames", "true"});
    write_file(p.root / "src/a.txt", "a\n");
    write_file(p.root / "src/b.txt", "b\n");
    git.git(p.root, {"add", "-A"});
    git.git(p.root, {"commit", "-q", "-m", "src"});
    git.git(p.root, {"push", "-q", "origin", "main"});
    const auto base = p.worktree("base");
    const auto top = p.worktree("top");
    git.git(top, {"reset", "-q", "--hard", "lol/base"});
    git.git(top, {"mv", "src", "lib"});
    git.git(top, {"commit", "-q", "-m", "lib"});
    write_file(top / "lib/.env", "the only copy\n");
    git.git(p.root, {"merge", "-q", "--squash", "lol/base"});
    write_file(p.root / "src/.env", "main's\n"); // becomes lib/.env in `top`
    git.git(p.root, {"add", "-f", "src/.env"});
    git.git(p.root, {"commit", "-q", "-m", "base (#1)"});
    git.git(p.root, {"push", "-q", "origin", "main"});
    const auto refused = restack_worktree(top, "main", {.head = p.head(base)}, git.runner());
    CHECK(slurp(top / "lib/.env") == "the only copy\n");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored lib/.env where main now tracks a file"));
}

TEST_CASE("app: a base that starts tracking a file where the stack has an ignored directory is not "
          "merged over it",
          "[app][worktree]") {
    Stack s("top.txt");
    write_file(s.top / "out/kept/notes.txt", "the stack's own, ignored\n");
    write_file(s.p.root / "out", "main's\n"); // a file, where `top` has a directory
    s.p.git.git(s.p.root, {"add", "-f", "out"});
    s.p.git.git(s.p.root, {"commit", "-q", "-m", "out"});
    s.p.git.git(s.p.root, {"push", "-q", "origin", "main"});
    // Failure first: git deletes such a directory in a merge, whatever --no-overwrite-ignore says.
    const auto refused = restack_worktree(s.top, "main", {.head = s.head}, s.p.git.runner());
    CHECK(slurp(s.top / "out/kept/notes.txt") == "the stack's own, ignored\n");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored out where main now tracks a file"));
}

TEST_CASE("app: a merge the user has open in a stacked worktree is left to the user",
          "[app][worktree]") {
    Stack s("top.txt");
    auto& git = s.p.git;
    // Its status is clean, yet it is not committed: only MERGE_HEAD tells.
    const auto side = s.p.worktree("side");
    git.git(s.top, {"merge", "-q", "--no-commit", "-s", "ours", "lol/side"});
    REQUIRE(git.git(s.top, {"status", "--porcelain", "--untracked-files=no"}).empty());
    const auto refused = restack_worktree(s.top, "main", {.head = s.head}, git.runner());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("a merge of its own is open"));
    CHECK(git.git(s.top, {"rev-parse", "MERGE_HEAD"}) == s.p.head(side) + "\n");
}

TEST_CASE("app: a restack's merge that stops is left open, with what is resolved in it",
          "[app][worktree]") {
    // Nothing said beforehand that it would: a commit was made just now.
    Stack s("top.txt");
    auto& git = s.p.git;
    const RunCommand racing = [&](std::span<const std::string> argv,
                                  const std::filesystem::path& cwd) {
        const bool merges = std::ranges::contains(argv, "--no-edit");
        if (merges) {
            s.commit(s.top, "base.txt", "mine\n");
        }
        auto r = git.runner()(argv, cwd);
        if (merges) { // the user is quick
            write_file(s.top / "base.txt", "resolved by hand\n");
            git.git(s.top, {"add", "base.txt"});
        }
        return r;
    };
    const auto stopped = restack_worktree(s.top, "main", {.head = s.head}, racing);
    REQUIRE_FALSE(stopped.has_value());
    CHECK(slurp(s.top / "base.txt") == "resolved by hand\n"); // failure first: aborted, and gone
    CHECK(git.git(s.top, {"rev-parse", "MERGE_HEAD"}) == s.head + "\n");
    CHECK(stopped.error().message.ends_with("did not finish and is open there"));
}

TEST_CASE("app: a git that cannot look ahead merges nothing into a stack", "[app][worktree]") {
    Stack s("top.txt");
    const auto before = s.p.head(s.top);
    const RunCommand old_git = [&](std::span<const std::string> argv,
                                   const std::filesystem::path& cwd) {
        return std::ranges::contains(argv, "merge-tree")
                   ? s.p.git.runner()(std::vector<std::string>{"git", "merge-tree", "--unknown"},
                                      cwd)
                   : s.p.git.runner()(argv, cwd);
    };
    const auto refused = restack_worktree(s.top, "main", {.head = s.head}, old_git);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("cannot tell beforehand"));
    CHECK(refused.error().fix.contains(" merge "));
    CHECK(s.p.head(s.top) == before);
}

TEST_CASE("app: a base that moves on while a restack looks is merged as it was looked at",
          "[app][worktree]") {
    Stack s("top.txt");
    auto& git = s.p.git;
    write_file(s.top / ".env", "the only copy\n");
    const auto seen = s.p.head(s.p.root);
    write_file(s.p.root / ".env", "main's\n");
    git.git(s.p.root, {"add", "-f", ".env"});
    git.git(s.p.root, {"commit", "-q", "-m", "env"});
    const auto later = s.p.head(s.p.root); // not pushed: another fetch brings it, below
    int merges = 0;
    const RunCommand racing = [&](std::span<const std::string> argv,
                                  const std::filesystem::path& cwd) {
        // The PR's head is merged first, then the base, whose checks are done by now.
        if (std::ranges::contains(argv, "--no-edit") && ++merges == 2) {
            git.git(s.top, {"update-ref", "refs/remotes/origin/main", later});
        }
        return git.runner()(argv, cwd);
    };
    const auto done = restack_worktree(s.top, "main", {.head = s.head}, racing);
    INFO((done ? std::string{} : done.error().message));
    CHECK(done == Restacked::merged);
    CHECK(slurp(s.top / ".env") == "the only copy\n"); // failure first: main's
    CHECK(git.git(s.top, {"merge-base", "HEAD", later}) == seen + "\n");
    CHECK(git.git(s.top, {"log", "-1", "--format=%s"}) == "Merge branch 'origin/main'\n");
}

TEST_CASE("app: a base that starts a directory where the stack has an ignored file is not merged "
          "over it",
          "[app][worktree]") {
    Stack s("top.txt");
    write_file(s.top / ".env", "TOKEN=the-only-copy\n"); // ignored here
    write_file(s.p.root / ".env/settings.json", "main's\n");
    s.p.git.git(s.p.root, {"add", "-f", ".env/settings.json"});
    s.p.git.git(s.p.root, {"commit", "-q", "-m", "settings"});
    s.p.git.git(s.p.root, {"push", "-q", "origin", "main"});
    // Failure first: git put the directory where the file was.
    const auto refused = restack_worktree(s.top, "main", {.head = s.head}, s.p.git.runner());
    CHECK(slurp(s.top / ".env") == "TOKEN=the-only-copy\n");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored .env where main now tracks a file"));
}

TEST_CASE("app: what a restack's first merge makes ignored is not overwritten by its second",
          "[app][worktree]") {
    Stack s("top.txt");
    auto& git = s.p.git;
    // The PR's last commit ignores `notes`; the base tracks it; `top` has one of its own.
    s.commit(s.base, ".gitignore", slurp(s.base / ".gitignore") + "notes\n");
    git.git(s.p.root, {"merge", "-q", "--squash", "lol/base"});
    git.git(s.p.root, {"commit", "-q", "-m", "base, again (#2)"});
    write_file(s.p.root / "notes", "main's\n");
    git.git(s.p.root, {"add", "-f", "notes"});
    git.git(s.p.root, {"commit", "-q", "-m", "notes"});
    git.git(s.p.root, {"push", "-q", "origin", "main"});
    write_file(s.top / "notes", "the only copy\n");
    const auto refused = restack_worktree(s.top, "main", {.head = s.p.head(s.base)}, git.runner());
    CHECK(slurp(s.top / "notes") == "the only copy\n");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored notes where main now tracks a file"));
}

TEST_CASE("app: a restack never aborts a merge somebody else began", "[app][worktree]") {
    Stack s("top.txt");
    auto& git = s.p.git;
    const auto side = s.p.worktree("side");
    s.commit(side, "top.txt", "side\n"); // conflicts with top's own
    bool begun = false;
    const RunCommand racing = [&](std::span<const std::string> argv,
                                  const std::filesystem::path& cwd) {
        if (!begun && std::ranges::contains(argv, "--no-edit")) { // lol's merge is next
            begun = true;
            [[maybe_unused]] const auto merged =
                git.runner()(std::vector<std::string>{"git", "merge", "-q", "lol/side"}, s.top);
            write_file(s.top / "top.txt", "resolved by hand\n");
            git.git(s.top, {"add", "top.txt"});
        }
        return git.runner()(argv, cwd);
    };
    const auto refused = restack_worktree(s.top, "main", {.head = s.head}, racing);
    REQUIRE(begun);
    REQUIRE_FALSE(refused.has_value());
    INFO(refused.error().message);
    CHECK(slurp(s.top / "top.txt") == "resolved by hand\n"); // failure first: aborted, and gone
    CHECK(git.git(s.top, {"rev-parse", "MERGE_HEAD"}) == s.p.head(side) + "\n");
    CHECK(refused.error().message.contains("could not merge"));
}

TEST_CASE("app: a commit made between a restack's two merges is never reset away",
          "[app][worktree]") {
    Stack s("top.txt");
    auto& git = s.p.git;
    s.commit(
        s.p.root, "top.txt", "main's own\n"); // the PR's head merges cleanly, the base does not
    git.git(s.p.root, {"push", "-q", "origin", "main"});
    std::string mine;
    const RunCommand racing = [&](std::span<const std::string> argv,
                                  const std::filesystem::path& cwd) {
        auto r = git.runner()(argv, cwd);
        if (mine.empty() && std::ranges::contains(argv, "--no-edit")) { // the first merge is made
            s.commit(s.top, "mine.txt", "mine\n");
            mine = s.p.head(s.top);
        }
        return r;
    };
    const auto done = restack_worktree(s.top, "main", {.head = s.head}, racing);
    REQUIRE_FALSE(done.has_value());
    INFO(done.error().message);
    REQUIRE_FALSE(mine.empty());
    CHECK(s.p.head(s.top) == mine); // failure first: the branch went back past it
    CHECK(slurp(s.top / "mine.txt") == "mine\n");
    CHECK(git.git(s.top, {"status", "--porcelain"}).empty());
    CHECK(done.error().message.contains(" in top.txt: "));
    CHECK(done.error().fix.ends_with("merge refs/remotes/origin/main")); // the first one is in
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

    const auto refused = restack_worktree(top, "main", {.head = merged_head}, p.git.runner());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored .env where main now tracks a file"));
    CHECK(slurp(top / ".env") == "TOKEN=the-only-copy\n");
}

TEST_CASE("app: what a worktree run left is told: its place, its branch, what is not merged",
          "[app][worktree]") {
    Pruning p;
    const auto tags = p.worktree("tags");  // one commit
    write_file(tags / "new/a.txt", "a\n"); // a new directory is not one file
    write_file(tags / "new/b.txt", "b\n");
    CHECK(work_left(tags, p.git.runner()) ==
          ".claude/worktrees/tags on lol/tags: 2 files not committed, 1 commit not in origin/main");
    p.git.git(tags, {"add", "-A"});
    p.git.git(tags, {"commit", "-q", "-m", "more"});
    CHECK(work_left(tags, p.git.runner()) ==
          ".claude/worktrees/tags on lol/tags: 2 commits not in origin/main");
    p.squash(tags); // failure first: "2 commits not in origin/main", of a PR that had landed
    CHECK_FALSE(work_left(tags, p.git.runner()).has_value());
    CHECK_FALSE(work_left(p.dir.path(), p.git.runner()).has_value()); // no repo: nothing claimed
}

TEST_CASE("app: work that git takes for a patch that landed is not taken for landed",
          "[app][worktree]") {
    Pruning p;
    const auto tree = p.worktree("tags");
    const auto commit = [&](const std::string& text) {
        write_file(tree / "loop.py", text);
        p.git.git(tree, {"add", "-A"});
        p.git.git(tree, {"commit", "-q", "-m", "work"});
    };
    const auto main_moves_on = [&] {
        write_file(p.root / "other.txt", "of somebody else\n");
        p.git.git(p.root, {"add", "-A"});
        p.git.git(p.root, {"commit", "-q", "-m", "other"});
    };
    // By a rebase merge: its commits, made again on main.
    const auto rebased = [&] {
        main_moves_on();
        p.git.git(p.root, {"cherry-pick", "main..lol/tags"});
        p.git.git(p.root, {"update-ref", "refs/remotes/origin/main", "main"});
    };
    commit("for t in tags:\n    add(t)\n    done()\n");
    // Failure first, each of them: nothing left, the worktree in the trash, and the next
    // `lol -w tags` began without it.
    SECTION("a line out of the loop, after a squash merge") {
        p.squash(tree);
        REQUIRE_FALSE(work_left(tree, p.git.runner()).has_value());
        commit("for t in tags:\n    add(t)\ndone()\n");
    }
    SECTION("no newline at the end, after a squash merge") {
        p.squash(tree);
        commit("for t in tags:\n    add(t)\n    done()");
    }
    SECTION("an image, after a squash merge") { // which no patch shows
        const std::string image{"\x89PNG\0one", 8};
        write_file(tree / "logo.png", image);
        commit("logo\n");
        p.squash(tree);
        REQUIRE_FALSE(work_left(tree, p.git.runner()).has_value());
        write_file(tree / "logo.png", image + "two");
        p.git.git(tree, {"commit", "-q", "-a", "-m", "work"});
    }
    SECTION("the commit written again, after a rebase merge") {
        rebased();
        REQUIRE_FALSE(work_left(tree, p.git.runner()).has_value());
        write_file(tree / "loop.py", "for t in tags:\n    add(t)\ndone()\n");
        p.git.git(tree, {"commit", "-q", "-a", "--amend", "-m", "work"});
    }
    SECTION("in a merge commit only") {
        main_moves_on();
        p.git.git(tree, {"merge", "-q", "--no-commit", "--no-ff", "main"});
        commit("for t in tags:\n    add(t)\n    done()\nresolved()\n");
        p.git.git(p.root, {"cherry-pick", "--no-merges", "main..lol/tags"});
        p.git.git(p.root, {"update-ref", "refs/remotes/origin/main", "main"});
    }
    const auto head = p.head(tree);
    CHECK(work_left(tree, p.git.runner()).value_or("").contains("not in origin/main"));
    CHECK(p.kept_why(p.prune(), tree) == "lol/tags is not merged into origin/main");
    p.git.git(p.root, {"worktree", "remove", tree.string()});
    const auto again = ensure_worktree(p.root, "tags", p.git.runner(), p.git.runner());
    REQUIRE(again.has_value());
    CHECK(p.head(again->path) == head);
}

TEST_CASE("app: a pull request larger than lol reads of a command has landed all the same",
          "[app][worktree]") {
    Pruning p;
    const auto tree = p.worktree("big");
    std::string lockfile;
    for (int i = 0; i < 4'000; ++i) {
        lockfile += std::format("package-{}: 1.0.{}\n", i, i);
    }
    write_file(tree / "lock.yaml", lockfile);
    p.git.git(tree, {"add", "-A"});
    p.git.git(tree, {"commit", "-q", "-m", "big"});
    p.squash(tree);
    // As run_command() cuts what it reads, at 16 KiB.
    const RunCommand run = [&p](std::span<const std::string> argv,
                                const std::filesystem::path& cwd) {
        constexpr std::size_t kCap = 16UZ * 1024;
        auto r = p.git.runner()(argv, cwd);
        if (r && r->out.size() > kCap) {
            r->out.resize(kCap);
            r->truncated = true;
        }
        return r;
    };
    SECTION("nothing is left of it, and its name starts fresh") {
        // Failure first: "2 commits not in origin/main", and new work went on top of the old.
        CHECK_FALSE(work_left(tree, run).has_value());
        p.git.git(p.root, {"worktree", "remove", tree.string()});
        const auto fresh = ensure_worktree(p.root, "big", run, run);
        REQUIRE(fresh.has_value());
        CHECK(p.head(fresh->path) == p.head(p.root));
    }
    SECTION("and a blank at its very end has not") {
        write_file(tree / "lock.yaml", lockfile + " ");
        p.git.git(tree, {"commit", "-q", "-a", "-m", "blank"});
        CHECK(work_left(tree, run).value_or("").contains("not in origin/main"));
    }
}

TEST_CASE("app: a merged branch that is checked out elsewhere keeps its name", "[app][worktree]") {
    Pruning p;
    // The user works on it, in the main checkout or in a worktree of their own.
    auto at = p.root;
    SECTION("in the main checkout") {
        p.git.git(p.root, {"checkout", "-q", "-b", "lol/tags"});
    }
    SECTION("in another worktree") {
        at = p.root / ".claude/worktrees/mine";
        p.git.git(p.root, {"worktree", "add", "-q", "-b", "lol/tags", at.string()});
    }
    write_file(at / "tags.txt", "tags\n");
    p.git.git(at, {"add", "-A"});
    p.git.git(at, {"commit", "-q", "-m", "tags"});
    p.git.git(at, {"push", "-q", "origin", "HEAD:main"});

    // Failure first: it was renamed to lol/trash/… under them, and their next commits went there.
    const auto refused = ensure_worktree(p.root, "tags", p.git.runner(), p.git.runner());
    REQUIRE_FALSE(refused.has_value());
    INFO(refused.error().message);
    CHECK(refused.error().message.contains(at.filename().string())); // git says where it is
    CHECK(p.git.git(at, {"branch", "--show-current"}) == "lol/tags\n");
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/trash/*"}).empty());
    CHECK_FALSE(std::filesystem::exists(p.root / ".claude/worktrees/tags"));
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

TEST_CASE("app: a signature that git shows in a log is no commit of a worktree's",
          "[app][worktree]") {
    Pruning p;
    p.sign();
    const auto fresh = ensure_worktree(p.root, "fresh", p.git.runner(), p.git.runner());
    REQUIRE(fresh.has_value());
    const auto merged = p.worktree("merged");
    p.land(merged);
    const auto r = p.prune();
    // Failure first: a reflog of one entry and its signature passed for work, and that had landed:
    // the worktree went to the trash before anybody had begun in it.
    CHECK(p.kept_why(r, fresh->path) ==
          "lol/fresh has no commits of its own yet: work not started is not merged");
    CHECK(p.kept_why(r, merged).empty());
    CHECK_FALSE(std::filesystem::exists(merged));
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

TEST_CASE("app: a worktree nobody ever committed in goes to the trash after two weeks, if clean",
          "[app][worktree]") {
    Pruning p;
    const auto opened = [&p](const std::string& name) {
        const auto wt = ensure_worktree(p.root, name, p.git.runner(), p.git.runner());
        REQUIRE(wt.has_value());
        return wt->path;
    };
    // Failure first: a worker that failed at once left its checkout and its build dir for good.
    const auto given_up = opened("given-up");
    cmake_tree(given_up / "build/debug", {"out"});
    const auto noted = opened("noted");
    write_file(noted / "NOTES", "mine\n");
    const auto edited = opened("edited");
    write_file(edited / "README.md", "an edit\n");
    const auto unknown = opened("unknown");
    std::filesystem::remove(p.root / ".git/logs/refs/heads/lol/unknown");

    const auto now = std::chrono::system_clock::now();
    CHECK(p.prune({.now = now + std::chrono::days{13}}).quarantined.empty());
    const auto r = p.prune({.now = now + std::chrono::days{15}});
    REQUIRE(r.quarantined.size() == 1);
    CHECK(listed(r, given_up));
    CHECK(std::filesystem::exists(r.quarantined.front() / "build/debug/out")); // whole, for a day
    CHECK(p.kept_why(r, noted) == "untracked NOTES would be lost");
    CHECK(p.kept_why(r, edited) == "changed README.md would be lost");
    CHECK(p.kept_why(r, unknown).contains("has no commits of its own yet"));
    CHECK(ensure_worktree(p.root, "given-up", p.git.runner(), p.git.runner()).has_value());
}

namespace {

// Counts the setups that waited for a heavy slot.
class CountingGate final : public lol::tools::HeavyGate {
public:
    std::vector<std::string> labels;

    boost::asio::awaitable<std::expected<std::unique_ptr<lol::tools::HeavyLease>, std::string>>
    acquire(std::string label, lol::tools::OnHeavyWait /*waits*/) override {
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

TEST_CASE("app: a worker that waits for another lol's setup of its worktree holds no heavy slot",
          "[app][worktree][concurrency]") {
    Pruning p;
    write_file(p.root / "CLAUDE.md", "## Commands\n```\ntrue   # setup\n```\n");
    p.git.git(p.root, {"add", "-A"});
    p.git.git(p.root, {"commit", "-q", "-m", "setup"});
    // `lol -w x` has made it, and holds its git dir while it waits for a slot to set it up.
    const RunCommand no_slot_yet = [](std::span<const std::string>, const std::filesystem::path&) {
        return std::expected<CommandResult, std::string>{std::unexpected("no slot yet")};
    };
    REQUIRE_FALSE(ensure_worktree(p.root, "x", p.git.runner(), no_slot_yet).has_value());
    lol::tools::UniqueFd setting_up(
        ::open((p.root / ".git/worktrees/x").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    REQUIRE(::flock(setting_up.get(), LOCK_EX) == 0);

    boost::asio::io_context io;
    boost::asio::thread_pool pool{2};
    CountingGate gate;
    GitWorktrees trees{p.root, p.git.runner(), pool.get_executor(), &gate};
    auto opening = boost::asio::co_spawn(io, trees.open("x"), boost::asio::use_future);
    const auto opened = [&opening] {
        return opening.wait_for(std::chrono::seconds{0}) == std::future_status::ready;
    };
    REQUIRE_FALSE(lol::test::run_until(io, opened, std::chrono::seconds{1}));
    // Failure first: it had one, the only one of a small machine, and each waited for the other.
    CHECK(gate.labels.empty());

    setting_up = {}; // set up, or given up: whose turn it is now does it
    REQUIRE(lol::test::run_until(io, opened));
    CHECK(opening.get().has_value());
    CHECK(gate.labels.size() == 1);
    pool.join();
}

TEST_CASE("app: whoever ends what lol started is told of what makes a worker's worktree ready",
          "[app][worktree][concurrency]") {
    Pruning p;
    write_file(p.dir.path() / ".gitconfig", "[protocol \"file\"]\n\tallow = always\n");
    const auto sub = p.dir.path() / "subrepo";
    std::filesystem::create_directories(sub);
    p.git.git(sub, {"init", "-q", "-b", "main"});
    write_file(sub / "s.txt", "from the submodule\n");
    p.git.git(sub, {"add", "-A"});
    p.git.git(sub, {"commit", "-q", "-m", "s"});
    write_file(p.root / "CLAUDE.md", "## Commands\n```\ntrue   # setup\n```\n");
    p.git.git(p.root, {"submodule", "add", "-q", sub.string(), "sub"});
    p.git.git(p.root, {"add", "-A"});
    p.git.git(p.root, {"commit", "-q", "-m", "sub"});
    // One that is done without: this process's own git may not clone from a path.
    p.git.git(p.root, {"config", "submodule.sub.update", "none"});

    boost::asio::io_context io;
    boost::asio::thread_pool pool{2};
    std::vector<std::string> started;
    std::vector<std::uint64_t> ended;
    const lol::tools::SpawnHooks hooks{
        .on_spawn =
            [&started](pid_t /*pgid*/, std::string_view cmd) {
                started.emplace_back(cmd);
                return started.size();
            },
        .on_exit = [&ended](std::uint64_t token) { ended.push_back(token); }};
    GitWorktrees trees{p.root, p.git.runner(), pool.get_executor(), nullptr, nullptr, hooks};
    // Failure first: nobody was told, so after a kill -9 of lol all they had started ran on.
    for (int i = 0; i < 2; ++i) { // the second time all is there
        const auto lease = lol::test::run(io, trees.open("x"));
        INFO((lease ? std::string{} : lease.error()));
        REQUIRE(lease.has_value());
        CHECK(started == std::vector<std::string>{"git", "sh"});
        CHECK(ended == std::vector<std::uint64_t>{1, 2});
    }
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
    // Named `.git` too: the directory above it is no checkout.
    const std::string name = GENERATE("repo.git", "metadata/.git");
    TempDir dir;
    std::filesystem::create_directories(dir.path() / "metadata");
    GitRunner git{dir.path()};
    const auto root = dir.path() / "repo";
    std::filesystem::create_directories(root);
    git.git(root, {"init", "-q", "-b", "main", "--separate-git-dir", (dir.path() / name).string()});
    write_file(root / "README.md", "# fixture\n");
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "init"});
    const auto outer = ensure_worktree(root, "a", git.runner(), git.runner());
    REQUIRE(outer.has_value());
    CHECK(same(outer->path, root / ".claude/worktrees/a"));
    const auto inner = ensure_worktree(outer->path, "b", git.runner(), git.runner());
    INFO((inner ? std::string{} : inner.error().message));
    REQUIRE(inner.has_value());
    CHECK(same(inner->path, root / ".claude/worktrees/b"));
    CHECK_FALSE(std::filesystem::exists(outer->path / ".claude/worktrees/b"));
}

TEST_CASE("app: a worktree that is gone but still git's is refused, and git's record kept",
          "[app][worktree]") {
    Pruning p;
    const auto wt = ensure_worktree(p.root, "mnt", p.git.runner(), p.git.runner());
    const auto other = ensure_worktree(p.root, "other", p.git.runner(), p.git.runner());
    REQUIRE(wt.has_value());
    REQUIRE(other.has_value());
    // A staged edit that is in no file: only git's record (its index) holds it.
    write_file(wt->path / "README.md", "staged\n");
    p.git.git(wt->path, {"add", "README.md"});
    write_file(wt->path / "README.md", "# fixture\n");
    // Both out of sight: a drive not mounted now.
    const auto away = p.dir.path() / "unmounted";
    const auto other_away = p.dir.path() / "other-unmounted";
    std::filesystem::rename(wt->path, away);
    std::filesystem::rename(other->path, other_away);

    const auto reopened = ensure_worktree(p.root, "mnt", p.git.runner(), p.git.runner());
    REQUIRE_FALSE(reopened.has_value());
    CHECK(reopened.error().message.contains("still has it as a worktree"));
    CHECK(reopened.error().fix.contains("worktree remove"));
    // Mounted again: nothing of either was dropped, the staged edit included.
    std::filesystem::rename(away, wt->path);
    std::filesystem::rename(other_away, other->path);
    CHECK(p.git.git(wt->path, {"diff", "--cached", "--name-only"}) == "README.md\n");
    CHECK(p.git.git(p.root, {"worktree", "list"}).contains("/.claude/worktrees/other "));
    REQUIRE(ensure_worktree(p.root, "mnt", p.git.runner(), p.git.runner()).has_value());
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

    // A merged branch whose worktree was deleted by hand: refused while git has its record; once
    // the user drops it, the landed PR is not joined again.
    const auto gone = p.worktree("gone");
    p.land(gone);
    std::filesystem::remove_all(gone);
    CHECK_FALSE(ensure_worktree(p.root, "gone", p.git.runner(), p.git.runner()).has_value());
    p.git.git(p.root, {"worktree", "remove", gone.string()});
    const auto back = ensure_worktree(p.root, "gone", p.git.runner(), p.git.runner());
    INFO((back ? std::string{} : back.error().message));
    REQUIRE(back.has_value());
    CHECK(p.head(back->path) == p.head(p.root));

    // Nor one that landed squashed, whose commits are nowhere else: its branch moves aside.
    const auto squashed = p.worktree("squashed");
    const auto squashed_head = p.head(squashed);
    p.squash(squashed);
    p.git.git(p.root, {"worktree", "remove", squashed.string()});
    const auto fresh = ensure_worktree(p.root, "squashed", p.git.runner(), p.git.runner());
    INFO((fresh ? std::string{} : fresh.error().message));
    REQUIRE(fresh.has_value());
    CHECK(p.head(fresh->path) == p.head(p.root));
    CHECK(p.git.git(p.root, {"branch", "--contains", squashed_head}).contains("lol/trash/"));

    // Work not merged is joined, as before.
    const auto open = p.worktree("open");
    const auto open_head = p.head(open);
    p.git.git(p.root, {"worktree", "remove", "--force", open.string()});
    const auto joined = ensure_worktree(p.root, "open", p.git.runner(), p.git.runner());
    REQUIRE(joined.has_value());
    CHECK(p.head(joined->path) == open_head);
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
}

TEST_CASE("app: a worktree opened while another lol checks its submodules out is handed over whole",
          "[app][worktree][concurrency]") {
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

    std::promise<void> under_way;
    GitRunner first_git{dir.path()};
    const RunCommand slow = [&](std::span<const std::string> argv,
                                const std::filesystem::path& cwd) {
        under_way.set_value();
        std::this_thread::sleep_for(std::chrono::milliseconds{500});
        return first_git.runner()(argv, cwd);
    };
    auto first = std::async(std::launch::async, [&] {
        return ensure_worktree(root, "wt", first_git.runner(), slow).has_value();
    });
    under_way.get_future().wait();
    // Failure first: it was given out at once, sub/ empty.
    const auto second = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(second.has_value());
    CHECK(slurp(second->path / "sub/s.txt") == "from the submodule\n");
    CHECK(first.get());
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

    // git refuses to move it, so lol says why it stays.
    const auto done = p.worktree("done");
    p.land(done);
    const auto r = p.prune();
    CHECK_FALSE(listed(r, done));
    CHECK(p.kept_why(r, done).contains("submodules are checked out"));
    CHECK(std::filesystem::exists(done / "sub/s.txt"));
}

TEST_CASE("app: a failed submodule checkout fails the open with the fix and keeps the worktree",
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

    // The submodule's remote is out of reach: the open fails, says how to fix it, removes nothing.
    const auto away = dir.path() / "subrepo-away";
    std::filesystem::rename(sub, away);
    const auto first = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE_FALSE(first.has_value());
    CHECK(first.error().message.contains("could not be checked out"));
    const auto path = root / ".claude" / "worktrees" / "wt";
    CHECK(first.error().fix ==
          std::format("git -C {} submodule update --init --recursive", path.string()));
    REQUIRE(std::filesystem::exists(path / "README.md"));
    CHECK(git.git(root, {"worktree", "list"}).contains(path.string()));

    // Work another open put there meanwhile is never touched; what was missing comes.
    write_file(path / "notes.txt", "mine\n");
    std::filesystem::rename(away, sub);
    const auto again = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again.has_value());
    CHECK_FALSE(again->created);
    CHECK(slurp(path / "notes.txt") == "mine\n");
    // Failure first: given out with sub/ empty, and not a word.
    CHECK(slurp(path / "sub/s.txt") == "from the submodule\n");
}

TEST_CASE("app: reopening a worktree never runs a submodule command in it", "[app][worktree]") {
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
    // Made and filled before (by hand here): a populated worktree with ignored files in it,
    // which an update to another recorded commit could overwrite.
    const auto path = root / ".claude" / "worktrees" / "wt";
    git.git(root, {"worktree", "add", "-q", "-b", "lol/wt", path.string()});
    git.git(path, {"submodule", "update", "-q", "--init", "--recursive"});

    // So a reopen runs nothing that touches submodules, through either runner.
    std::vector<std::string> ran;
    const auto runner = git.runner();
    const RunCommand recording = [&ran, &runner](std::span<const std::string> argv,
                                                 const std::filesystem::path& cwd) {
        for (const auto& word : argv) {
            ran.push_back(word);
        }
        return runner(argv, cwd);
    };
    const auto again = ensure_worktree(root, "wt", recording, recording);
    REQUIRE(again.has_value());
    CHECK_FALSE(again->created);
    CHECK_FALSE(std::ranges::contains(ran, std::string{"submodule"}));
    CHECK(slurp(again->path / "sub/s.txt") == "from the submodule\n");
}
