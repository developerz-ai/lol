// What a push sends, read before it goes (09 § What is committed was scanned): which commits count,
// their messages, and how many git processes it takes. The stop on a bash line itself is in
// tools_bash_test.cpp.

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

using namespace lol::tools;

namespace {

const std::string kKey = std::string("sk-") + "abcdefghijklmnopqrstuvwxyz1234567890"; // made up
// Of a home directory: in one piece the check of the public tree takes it for a real one.
const std::string kHomeFile = std::string("/ho") + "me/jane/notes.md";

// A clone of its own remote with one commit in it, and a session's one bash tool.
struct Clone {
    lol::test::ToolHarness h;
    Tool bash = bash_tool();
    int gits = 0; // the programs lol started, but the shell of the call

    Clone() {
        must("git init -q --bare -b main r.git && git clone -q r.git w 2>/dev/null; cd w && git "
             "checkout -q -B main && git config user.name t && git config user.email "
             "t@example.com && echo a > a.txt && git add . && git commit -qm base && git push -q "
             "origin main && git config push.default current");
        h.repo_root = h.cwd;
        h.services.on_spawn = [this](pid_t, std::string_view program) {
            gits += program == "git" ? 1 : 0;
            return std::uint64_t{1};
        };
    }

    ToolResult run(const std::string& line) {
        gits = 0;
        return h.call(bash, {{"command", line}});
    }

    void must(const std::string& line) {
        const auto r = run(line);
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
    }

    // By a script, which no stop on the line sees.
    void by_script(const std::string& lines) {
        lol::test::put(h.dir, "s.sh", "set -e\n" + lines);
        must("sh ../s.sh");
    }

    // Why the push of this branch does not go; empty: it went.
    std::string push() {
        const auto r = run("git push -q");
        CHECK_FALSE(r.content.contains(kKey));
        return r.is_error ? r.content : std::string();
    }
};

} // namespace

TEST_CASE("a push reads the message of a merge commit as well", "[tools][git_stop]") {
    // Before, `--no-merges` left it out, and nothing stops at a `git merge -m` on the line either.
    Clone c;
    c.by_script("git checkout -q -b x && git commit -q --allow-empty -m x && git checkout -q main");
    c.must("git merge -q --no-ff -m 'merge x with " + kKey + "' x");
    const auto why = c.push();
    CAPTURE(why);
    CHECK(why.contains("the message of a commit it sends"));
    CHECK(why.contains("line 1 holds a secret"));
    // As the refusal says, it stays a merge.
    c.must("git commit -q --amend -m 'merge x'");
    CHECK(c.push().empty());
    CHECK(c.run("git cat-file -p HEAD | grep -c ^parent").content.contains("\n2"));
}

TEST_CASE("a push that a variable or a function's arguments name is stopped as well",
          "[tools][git_stop]") {
    for (const auto* push : {"G=git; $G push -q",
                             "G=$(command -v git); \"$G\" push -q",
                             "run() { echo \"+ $*\"; \"$@\"; }; run git push -q",
                             "for c in 'status -s' 'push -q'; do git $c; done",
                             "CMD='git push -q'; bash -c \"$CMD\""}) {
        CAPTURE(push);
        Clone c;
        c.by_script("echo 'K=" + kKey + "' >> a.txt; git commit -qam keyed\n");
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("- a.txt:2: "));
        CHECK(c.run("git status -sb").content.contains("ahead 1"));
    }
}

TEST_CASE("a push names the commit whose message must not go, and the line in it",
          "[tools][git_stop]") {
    Clone c;
    c.by_script("git commit -q --allow-empty -m one\n"
                "git commit -q --allow-empty -m \"$(printf 'two\\n\\nsee " +
                kHomeFile +
                "')\"\n"
                "git rev-parse --short=12 HEAD > ../bad\n"
                "git commit -q --allow-empty -m three\n");
    const auto bad = read_file(c.h.dir / "bad").value().substr(0, 12);
    const auto why = c.push();
    CAPTURE(why, bad);
    CHECK(why.contains(bad));
    CHECK(why.contains("line 3 names a local home directory")); // of that message, not of all
    c.must("git reset -q --soft " + bad + "~1 && git commit -q --allow-empty -m two");
    CHECK(c.push().empty());
}

TEST_CASE("a push goes by when a commit was made here, not by the date it says",
          "[tools][git_stop]") {
    const std::string keyed = "echo 'K=" + kKey + "' >> a.txt; git commit -qam keyed\n";
    const std::string old = "GIT_COMMITTER_DATE='2026-01-02T03:04:05Z' ";
    SECTION("an old date on top of it hides nothing") {
        // `git log --since` ends at the first commit that is older.
        Clone c;
        c.by_script(keyed + old + "git commit -q --allow-empty -m top\n");
        CHECK(c.push().contains("- a.txt:2: "));
    }
    SECTION("a rebase that keeps the dates of the authors") {
        Clone c;
        c.by_script("git checkout -q -b x\n"
                    "GIT_AUTHOR_DATE='2026-01-02T03:04:05Z' " +
                    keyed.substr(keyed.find(';') + 2, 0) + "sh -c \"" + "echo 'K=" + kKey +
                    "' >> a.txt; git commit -qam keyed\"\n" +
                    "git checkout -q main && git commit -q --allow-empty -m main && git push -q\n"
                    "git checkout -q x && git rebase -q --committer-date-is-author-date main\n");
        CHECK(c.run("git log -1 --format=%cs").content.contains("2026-01-02"));
        CHECK(c.push().contains("- a.txt:2: "));
    }
    SECTION("a commit of the user's from before lol that only was checked out since") {
        Clone c;
        const auto by_hand = "cd '" + c.h.cwd.string() + "' && git checkout -q -b theirs && " +
                             "echo 'K=" + kKey + "' >> a.txt && " + old +
                             "git commit -qam theirs && git checkout -q main";
        REQUIRE(std::system(by_hand.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
        c.must("git switch -q theirs && git commit -q --allow-empty -m mine");
        CHECK(c.push().empty());
    }
}

TEST_CASE("a commit or a push costs as few git processes as it needs", "[tools][git_stop]") {
    Clone c;
    c.must("echo b >> a.txt; git add a.txt; git commit -qm b");
    CHECK(c.gits == 1); // the staged diff; before, 2
    c.must("echo c >> a.txt; git commit -qam c");
    CHECK(c.gits == 2); // and the working tree's; before, 3
    c.must("git push -q");
    CHECK(c.gits == 2); // which commits, and what is in them; before, 4
    c.must("git push -q");
    CHECK(c.gits == 1); // none
    // One that is refused is not read again, a git for each commit, to find which it was.
    c.by_script("for n in 1 2 3; do git commit -q --allow-empty -m $n; done\necho 'K=" + kKey +
                "' >> a.txt; git commit -qam keyed\n");
    CHECK(c.push().contains("- a.txt:4: "));
    CHECK(c.gits == 2);
    // Outside a repository git itself says what is wrong.
    const auto none = c.run("cd .. && git commit -qm x");
    CHECK(none.is_error);
    CHECK(none.content.contains("not a git repository"));
}

TEST_CASE("a push of a file with NULs and of a message without an end is read right",
          "[tools][git_stop]") {
    // Lines of the diff that hold a NUL are no start of a commit, wherever the output is cut.
    Clone c;
    c.by_script(
        "{ head -c 9000 /dev/zero | tr '\\0' 'x' | fold -w 80; printf 'a\\0b\\n\\0\\0\\nK=" + kKey +
        "\\n'; } > n.txt\ngit add n.txt; git commit -qm nul\n"
        "git commit -q --allow-empty --cleanup=verbatim -m 'no end'\n");
    const auto why = c.push();
    CAPTURE(why);
    CHECK(why.contains("- n.txt:"));
}
