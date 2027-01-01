// The user's uncommitted files once they are committed (09 § Guards): the record is as old as the
// request, so bash asks git which of them HEAD holds by now, before it refuses a command for them.

#include "lol/guards/user_work.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>

using namespace lol::tools;

namespace {

// A checkout in which the user had changed `calc.py` and `src/lib.py`, deleted `old.txt` and made
// `notes.txt` before the request.
struct Checkout {
    lol::test::ToolHarness h;
    std::shared_ptr<lol::guards::UserWork> work = std::make_shared<lol::guards::UserWork>();

    Checkout() {
        put(h.dir, "calc.py", "base\n");
        put(h.dir, "src/lib.py", "base\n");
        put(h.dir, "old.txt", "base\n");
        sh("git init -q && git config user.name t && git config user.email t@example.com && "
           "git add -A && git commit -qm base");
        put(h.dir, "calc.py", "the user's\n");
        put(h.dir, "src/lib.py", "the user's\n");
        put(h.dir, "notes.txt", "the user's\n");
        std::filesystem::remove(h.dir / "old.txt");
        work->root = std::filesystem::canonical(h.dir.path());
        work->files = {{.path = "calc.py", .hash = 1, .untracked = false},
                       {.path = "notes.txt", .hash = 1, .untracked = true},
                       {.path = "old.txt", .hash = 0, .untracked = false},
                       {.path = "src/lib.py", .hash = 1, .untracked = false}};
    }

    // Before anybody guards the user's work.
    void sh(const std::string& command) {
        h.services.user_work = nullptr;
        const auto r = h.call(bash_tool(), {{"command", command}});
        INFO(command << "\n" << r.content);
        REQUIRE_FALSE(r.is_error);
    }

    ToolResult guarded(const std::string& command) {
        h.services.user_work = [this] { return work; };
        return h.call(bash_tool(), {{"command", command}});
    }

    void commit_all() { sh("git add -A && git commit -qm theirs"); }
};

} // namespace

TEST_CASE("user files: what is committed as it lies there is no uncommitted work any more",
          "[tools][bash]") {
    // The run committed them, as it was asked, and could then switch, reset or delete nothing:
    // "would lose the user's uncommitted work".
    Checkout c;
    const std::string command = GENERATE("rm notes.txt",
                                         "git checkout -- calc.py",
                                         "git checkout -f HEAD",
                                         "git reset -q --hard", // `old.txt` does not come back
                                         "rm -rf src",
                                         "rm $(git ls-files)");
    CAPTURE(command);
    const auto before = c.guarded(command);
    CHECK(before.is_error);
    CHECK(before.content.starts_with("refused: "));
    c.commit_all();
    const auto r = c.guarded(command);
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK_FALSE(r.content.contains("kept"));
    CHECK(c.work->files.size() == 4); // asked anew each time: what they edit next is theirs
}

TEST_CASE("user files: one that HEAD does not hold byte for byte stays the user's",
          "[tools][bash]") {
    struct Row {
        std::string since; // the commit
        std::string command;
    };

    const auto row = GENERATE(
        Row{.since = "echo more >> calc.py", .command = "git checkout -- calc.py"},
        Row{.since = "echo more >> calc.py", .command = "git reset -q --hard"},
        // On disk it is HEAD's, and the index holds another version.
        Row{.since = "echo staged > calc.py && git add calc.py && git show HEAD:calc.py > calc.py",
            .command = "git reset -q --hard"},
        Row{.since = "git rm -q --cached notes.txt && echo notes.txt > .gitignore",
            .command = "rm notes.txt"},
        // The commit is gone again.
        Row{.since = "git reset -q HEAD~1", .command = "rm notes.txt"},
        // Git was told to look away.
        Row{.since = "git update-index --assume-unchanged calc.py && echo more >> calc.py",
            .command = "rm calc.py"},
        Row{.since = "git update-index --skip-worktree calc.py && echo more >> calc.py",
            .command = "rm calc.py"},
        Row{.since = "chmod +x calc.py", .command = "git checkout -- calc.py"},
        // They made it anew.
        Row{.since = "echo anew > old.txt", .command = "rm old.txt"});
    CAPTURE(row.since, row.command);
    Checkout c;
    c.commit_all();
    c.sh(row.since);
    const auto r = c.guarded(row.command);
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.starts_with("refused: "));
}

TEST_CASE("user files: what a filter keeps out of git is not committed", "[tools][bash]") {
    // As `nbstripout` does with a notebook's outputs: `git status` is clean, and HEAD has no line
    // of them.
    Checkout c;
    put(c.h.dir, ".gitattributes", "*.nb filter=strip\n");
    put(c.h.dir, "plot.nb", "cell\nout: three hours of work\n");
    c.work->files.insert(c.work->files.begin() + 3,
                         {.path = "plot.nb", .hash = 1, .untracked = true});
    c.sh("git config filter.strip.clean 'grep -v ^out:'");
    c.commit_all();
    c.sh("git show HEAD:plot.nb | grep cell && test -z \"$(git status --porcelain)\"");
    const auto r = c.guarded("rm plot.nb");
    INFO(r.content);
    CHECK(r.content.starts_with("refused: rm would lose the user's uncommitted work"));
    CHECK_FALSE(c.guarded("rm notes.txt").is_error);
}

TEST_CASE("user files: of several, the ones not committed are named, and kept", "[tools][bash]") {
    Checkout c;
    c.sh("git add calc.py && git commit -qm theirs");
    const auto r = c.guarded("rm -f calc.py notes.txt");
    INFO(r.content);
    CHECK(r.content.contains("there since before this request: notes.txt."));
    CHECK(std::filesystem::exists(c.h.dir / "calc.py"));

    c.work->asked = {"remove calc.py and notes.txt"};
    const auto asked = c.guarded("rm -f calc.py notes.txt");
    INFO(asked.content);
    CHECK_FALSE(asked.is_error);
    CHECK(asked.content.contains("kept a copy of the user's notes.txt in "));
    CHECK_FALSE(std::filesystem::exists(c.h.dir / "tmp" / "lol" / "kept" / "calc.py"));
}

TEST_CASE("user files: when git cannot say, all of them count, and the refusal says why",
          "[tools][bash]") {
    Checkout c;
    c.commit_all();
    const lol::test::TempDir bin;
    const auto broken = GENERATE("status", "cat-file", "hash-object");
    CAPTURE(broken);
    std::ofstream(bin / "git") << std::format(
        "#!/bin/sh\nfor each; do [ \"$each\" != {} ] || {{ echo 'no luck' >&2; exit 1; }}; done\n"
        "exec '{}' \"$@\"\n",
        broken,
        find_program("git").string());
    std::filesystem::permissions(bin / "git", std::filesystem::perms::owner_all);
    const auto path = std::format("{}:/usr/bin:/bin", bin.path().string());
    const lol::test::ScopedEnv env({{"PATH", path.c_str()}});
    const auto r = c.guarded("rm notes.txt");
    INFO(r.content);
    CHECK(r.content.starts_with("refused: rm would lose the user's uncommitted work"));
    CHECK(r.content.contains("[which of the user's files are committed by now is not known: git "));
    CHECK(r.content.contains("exit 1: no luck]"));
    CHECK(std::filesystem::exists(c.h.dir / "notes.txt"));
}
