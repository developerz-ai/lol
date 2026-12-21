// Letting worktrees go (the trash, an unused one's removal) and following a merged base.
#include "lol/app/worktree.hpp"
#include "lol/app/worktree_remove.hpp"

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
        git.git(root, {"update-ref", "refs/remotes/origin/main", "main"}); // as a push leaves it
    }

    std::string head(const std::filesystem::path& wt) {
        auto h = git.git(wt, {"rev-parse", "HEAD"});
        return h.substr(0, h.size() - 1);
    }

    PruneReport prune(PruneOptions options = {}) {
        options.base = "origin/main";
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
// fd to write it (`sh`, fd 3), or a shared writable mapping whose fd it closed (`python3`); or only
// one to read it, as a pager does.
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

    static Holder writer(const std::filesystem::path& held) {
        return {"sh", "exec 3>> \"$0\"; exec sleep 60", held};
    }

    static Holder reader(const std::filesystem::path& held) {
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

TEST_CASE("app: the trash is emptied beside processes nobody may look into", "[app][worktree]") {
    namespace fs = std::filesystem;
    std::error_code denied;
    (void)fs::directory_iterator("/proc/1/fd", denied);
    if (!denied) {
        SKIP("every process can be looked into here (root): nothing to be in the way");
    }
    Pruning p;
    const auto trashed = trashed_build(p, "week");
    // Failure first: init, sshd, an ssh or gpg agent, a browser's sandbox made it stay for good.
    const auto r = p.prune(eight_days_on());
    INFO(p.kept_why(r, trashed));
    CHECK(r.removed.size() == 1);
    CHECK_FALSE(fs::exists(trashed));
    CHECK_FALSE(p.git.git(p.root, {"worktree", "list"}).contains(".trash"));
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/trash/*"}).empty());
}

TEST_CASE("app: a worktree something can still write to is not deleted from the trash",
          "[app][worktree][concurrency]") {
    namespace fs = std::filesystem;
    Pruning p;
    const auto trashed = trashed_build(p, "held");
    auto pager = Holder::reader(trashed / "held.txt"); // reads on, whatever happens to the file
    REQUIRE(pager.holding());
    {
        auto editor = Holder::writer(trashed / "build/debug/lol");
        REQUIRE(editor.holding());
        const auto held = p.prune(eight_days_on());
        CHECK(held.removed.empty());
        CHECK(p.kept_why(held, trashed) == "a process has build/debug/lol open for writing");
    }
    {
        // An editor that closed its fd, but not its mapping.
        auto mapper = Holder::mapping(trashed / "held.txt");
        REQUIRE(mapper.holding());
        const auto held = p.prune(eight_days_on());
        CHECK(held.removed.empty());
        CHECK(p.kept_why(held, trashed) == "a process has held.txt open for writing");
    }
    CHECK(slurp(trashed / "build/debug/lol") == "built"); // whole, where it was
    CHECK(slurp(trashed / "held.txt") == "held\n");
    CHECK_FALSE(fs::exists(trashed.parent_path() / ("deleting-" + trashed.filename().string())));

    const auto freed = p.prune(eight_days_on()); // nobody writes there any more
    INFO(p.kept_why(freed, trashed));
    CHECK(freed.removed.size() == 1);
    CHECK_FALSE(fs::exists(trashed));
}

TEST_CASE("app: a removal a kill cut short is taken up by the next prune", "[app][worktree]") {
    namespace fs = std::filesystem;
    Pruning p;
    const auto trashed = trashed_build(p, "cut");
    const auto deleting = trashed.parent_path() / ("deleting-" + trashed.filename().string());
    const auto cut = [&] {
        p.git.git(p.root, {"worktree", "move", trashed.string(), deleting.string()});
    };

    SECTION("some of its files were gone: they are git's, and it goes in one round") {
        cut();
        fs::remove(deleting / "cut.txt");
        const auto r = p.prune(eight_days_on());
        INFO(p.kept_why(r, trashed));
        CHECK(r.removed.size() == 1);
    }
    SECTION("something was written there since: whole again, and it stays") {
        cut();
        fs::remove(deleting / "cut.txt");
        fs::remove(deleting / ".git");
        write_file(deleting / "NOTES", "mine\n");
        const auto r = p.prune(eight_days_on());
        CHECK(p.kept_why(r, trashed) == "untracked NOTES would be lost");
        CHECK(slurp(trashed / "NOTES") == "mine\n");
        CHECK(slurp(trashed / "cut.txt") == "cut\n");
        return;
    }
    SECTION("only git's record was left") {
        cut();
        fs::remove_all(deleting);
        (void)p.prune(eight_days_on());
    }
    CHECK_FALSE(fs::exists(trashed));
    CHECK_FALSE(fs::exists(deleting));
    CHECK_FALSE(p.git.git(p.root, {"worktree", "list"}).contains(".trash"));
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/trash/*"}).empty());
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

    const auto refused = restack_worktree(top, "main", {.head = merged_head}, p.git.runner());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().message.contains("ignored .env"));
    CHECK(slurp(top / ".env") == "TOKEN=the-only-copy\n");
}

TEST_CASE("app: what a worktree run left is told: its place, its branch, what is not merged",
          "[app][worktree]") {
    Pruning p;
    const auto tags = p.worktree("tags"); // one commit
    write_file(tags / "a.txt", "a\n");
    write_file(tags / "b.txt", "b\n");
    CHECK(work_left(tags, p.git.runner()) ==
          ".claude/worktrees/tags on lol/tags: 2 files not committed, 1 commit not in origin/main");
    p.git.git(tags, {"add", "-A"});
    p.git.git(tags, {"commit", "-q", "-m", "more"});
    CHECK(work_left(tags, p.git.runner()) ==
          ".claude/worktrees/tags on lol/tags: 2 commits not in origin/main");
    p.land(tags);
    CHECK_FALSE(work_left(tags, p.git.runner()).has_value());
    CHECK_FALSE(work_left(p.dir.path(), p.git.runner()).has_value()); // no repo: nothing claimed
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

TEST_CASE("app: a file made through a directory held open across the move keeps the worktree",
          "[app][worktree]") {
    Pruning p;
    const auto unused = ensure_worktree(p.root, "held", p.git.runner(), p.git.runner());
    REQUIRE(unused.has_value());
    // Opened before the move: through it, a file is still made after every check of git's.
    const int dir_fd = ::open(unused->path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    REQUIRE(dir_fd >= 0);
    int looks = 0;
    const RunCommand racing = [&](std::span<const std::string> argv,
                                  const std::filesystem::path& cwd) {
        auto r = p.git.runner()(argv, cwd);
        if (std::ranges::contains(argv, "ls-files") && ++looks == 3) { // git's last word
            const int late = ::openat(dir_fd, "late.txt", O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
            CHECK(::write(late, "mine\n", 5) == 5);
            ::close(late);
        }
        return r;
    };
    const auto gone = discard_unused(unused->path, racing);
    REQUIRE(looks >= 3);
    REQUIRE_FALSE(gone.has_value());
    CHECK(gone.error() == "late.txt would be lost");
    CHECK(slurp(unused->path / "late.txt") == "mine\n");
    CHECK(std::filesystem::exists(unused->path / "README.md"));
    CHECK(p.git.git(p.root, {"branch", "--list", "lol/held"}).contains("lol/held"));
    // Held open, with nothing in it to lose, it goes: no file can be made in it any more.
    std::filesystem::remove(unused->path / "late.txt");
    REQUIRE(discard_unused(unused->path, p.git.runner()).has_value());
    CHECK_FALSE(std::filesystem::exists(unused->path));
    CHECK(::openat(dir_fd, "later.txt", O_WRONLY | O_CREAT | O_CLOEXEC, 0600) < 0);
    ::close(dir_fd);
}

TEST_CASE("app: a removal deletes nothing that changed or appeared after the check",
          "[app][worktree]") {
    namespace fs = std::filesystem;
    TempDir dir;
    const auto tree = dir.path() / "tree";
    write_file(tree / ".git", "gitdir: elsewhere\n");
    write_file(tree / "a/one.txt", "one\n");
    write_file(tree / "b/out.o", "built");
    worktrees::Removal removal{.tree = tree,
                               .held_by_git = {"a/one.txt"},
                               .checked = worktrees::file_clock(),
                               .made_again = [](const std::string& f) { return f == "b/out.o"; }};
    ++removal.checked.tv_sec; // the fixture's files are older than the check

    SECTION("a file nobody gives back stops it before anything goes") {
        write_file(tree / "a/new.txt", "mine\n");
        const auto r = worktrees::remove_files(removal);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().why == "a/new.txt would be lost");
        CHECK_FALSE(r.error().begun);
        CHECK(fs::exists(tree / "b/out.o"));
    }
    SECTION("a tracked file changed since") {
        removal.checked = {};
        const auto r = worktrees::remove_files(removal);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().why == "a/one.txt changed while it was being removed");
        CHECK(slurp(tree / "a/one.txt") == "one\n");
    }
    SECTION("a file that appears once the look is over") {
        removal.made_again = [&](const std::string&) {
            // Asked while the files found are looked at: this one was not found.
            write_file(tree / "a/late.txt", "mine\n");
            return true;
        };
        const auto r = worktrees::remove_files(removal);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().begun);
        CHECK(r.error().why == "something appeared in a while it was being removed");
        CHECK(slurp(tree / "a/late.txt") == "mine\n");
    }
    SECTION("all proven: only the tree and its .git are left") {
        REQUIRE(worktrees::remove_files(removal).has_value());
        CHECK(std::distance(fs::directory_iterator(tree), {}) == 1);
        CHECK(fs::exists(tree / ".git"));
    }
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

    // Work another open put there meanwhile is never touched; the fix fills the submodule.
    write_file(path / "notes.txt", "mine\n");
    std::filesystem::rename(away, sub);
    const auto again = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((again ? std::string{} : again.error().message));
    REQUIRE(again.has_value());
    CHECK_FALSE(again->created);
    CHECK(slurp(path / "notes.txt") == "mine\n");
    git.git(path, {"submodule", "update", "-q", "--init", "--recursive"});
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
