// What a push sends, read before it goes (09 § What is committed was scanned): which commits count,
// their messages, and how many git processes it takes. The stop on a bash line itself is in
// tools_bash_test.cpp.

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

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

// A clone on a feature branch, whose own `main` is not the remote's any more.
struct Feature : Clone {
    Feature() {
        must("git -C ../r.git config receive.denyDeleteCurrent ignore; git config push.default "
             "simple; git commit -q --amend -m other; git checkout -q -b feat; git commit -q "
             "--allow-empty -m feat; git push -q -u origin feat; git push -q origin feat:x");
    }

    [[nodiscard]] bool main_is_there() {
        return run("git -C ../r.git log -1 --format=%s main").content.contains("base");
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

TEST_CASE(
    "a push that rewrites or deletes the default branch is refused by what the shell made of it",
    "[tools][git_stop]") {
    // Before the line runs, `$B` may be any branch: read as it is written, each of these went.
    for (const auto* push :
         {"B=main; git push -q -f origin \"$B\"",
          "B=$(git branch --show-current); git push -q -f origin $B",
          "git push -q --force-with-lease origin \"$(git branch --show-current)\"",
          "F=--force; git push -q $F origin HEAD",
          "send() { git push -q \"$@\"; }; send -f origin main",
          "git push -q -f origin @",
          "B=main; git push -q origin --delete $B",
          "git push -q --del origin main", // git takes an option by its first letters
          "git push -q --mir origin",
          "B=main; git push -q origin :$B"}) {
        CAPTURE(push);
        Clone c;
        c.must("git -C ../r.git config receive.denyDeleteCurrent ignore; git commit -q --amend "
               "-m other");
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("the shared default branch"));
        CHECK(c.run("git -C ../r.git log -1 --format=%s main").content.contains("base"));
        CHECK_FALSE(c.run("B=x; git push -q -f origin HEAD:$B").is_error);
    }
}

TEST_CASE("a push that a pattern, a longer name or the configuration sends to the default branch "
          "is refused",
          "[tools][git_stop]") {
    Feature c;
    for (const auto* push :
         {"git push -q -f origin 'refs/heads/*'",
          "git push -q origin '+refs/heads/*:refs/heads/*'",
          "git push -q -f origin 'refs/heads/m*:refs/heads/m*'",
          "git push -q -f origin '*:*'",
          "git push -q -f origin :",
          "git push -q origin +:",
          "git push -q -f origin HEAD:heads/main",
          "git push -q -f origin heads/main",
          "git push -q origin --delete heads/main",
          "git push -q origin :heads/main",
          "git -c push.default=matching push -q -f",
          "git config push.default matching; git push -q -f origin",
          "git -c remote.origin.push=refs/heads/*:refs/heads/* push -q -f",
          "git -c remote.origin.push=HEAD:main push -q -f origin",
          // What the clone has not goes from the remote.
          "git branch -q -D main; git push -q --prune origin 'refs/heads/*:refs/heads/*'",
          "git push -q --prune --all origin"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("the shared default branch"));
    }
    CHECK(c.main_is_there());
}

TEST_CASE("a forced push that leaves the default branch alone goes", "[tools][git_stop]") {
    Feature c;
    for (const auto* push : {"git push -q -f origin 'refs/heads/f*'",
                             "git push -q -f origin 'refs/heads/*:refs/heads/mine/*'",
                             "git push -q --prune origin 'refs/heads/f*:refs/heads/f*'",
                             "git push -q -f",
                             "git push -q -f origin",
                             "git -c push.default=current push -q -f",
                             "git -c remote.origin.push=HEAD push -q -f",
                             "git -c remote.other.push=refs/heads/main push -q -f origin",
                             "git checkout -q main && git push -q -f --tags"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        INFO(r.content);
        CHECK_FALSE(r.is_error);
    }
    CHECK(c.main_is_there());
}

TEST_CASE("a push of a name goes where the configuration sends that name", "[tools][git_stop]") {
    Feature c;
    c.must("git branch -q my/main; git branch -q up; git branch -q -u origin/main up; git remote "
           "add other ../r.git");
    for (const auto* push :
         {"git -c push.default=upstream push -q -f origin up",
          "git -c push.default=tracking push -q -f origin x heads/up",
          "git -c push.default=upstream push -q --force-with-lease ../r.git up",
          "git -c remote.origin.push=refs/heads/feat:refs/heads/main push -q -f origin feat",
          "git -c remote.origin.push='refs/heads/my/*:refs/heads/*' push -q -f origin my/main",
          // Forced without a `-f`.
          "git -c remote.origin.push=+refs/heads/feat:refs/heads/main push -q origin feat",
          "git -c remote.origin.push='+refs/heads/*:refs/heads/*' push -q",
          "git -c remote.origin.mirror=true push -q",
          // The remote is not named: as git finds it.
          "git -c remote.other.push=HEAD:main -c branch.feat.pushRemote=other push -q -f",
          "git -c remote.other.push=HEAD:main -c remote.pushDefault=other push -q -f",
          "git -c remote.other.push=HEAD:main -c branch.feat.remote=other push -q -f",
          "git checkout -q up; git -c push.default=upstream push -q -f"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("the shared default branch"));
    }
    CHECK(c.main_is_there());
    c.must("git checkout -q feat");
    for (const auto* push :
         {"git -c push.default=upstream push -q -f origin HEAD",
          "git -c push.default=upstream push -q origin +feat",
          "git -c push.default=upstream push -q -f origin feat",
          "git -c remote.origin.push=feat:main push -q -f origin feat", // no full name: no match
          "git -c remote.origin.push=refs/heads/main:refs/heads/main push -q -f origin feat",
          "git -c remote.other.push=refs/heads/main:refs/heads/main push -q -f",
          "git -c remote.other.mirror=true push -q -f"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        INFO(r.content);
        CHECK_FALSE(r.is_error);
    }
    // The first row that fits counts.
    c.must("git config remote.origin.push refs/heads/feat:x");
    c.must("git -c remote.origin.push=refs/heads/feat:main push -q -f origin feat");
    CHECK(c.main_is_there());
}

TEST_CASE("a push to the one remote there is, by whatever name", "[tools][git_stop]") {
    Feature c;
    c.must("git branch -q --unset-upstream; git remote rename origin up; git config push.default "
           "current");
    CHECK(c.run("git -c remote.up.push=HEAD:main push -q -f").content.contains("default branch"));
    CHECK(c.main_is_there());
    c.must("git push -q -f");
}

TEST_CASE("an option of a push takes its value from the next word, by its first letters too",
          "[tools][git_stop]") {
    Feature c;
    c.must("git checkout -q main");
    for (const auto* push : {"git push -q --recurse-submodules on-demand -f origin",
                             "git push -q --recurse on-demand -f origin main",
                             "git push -q --recei git-receive-pack -f origin main",
                             "git push -q --exe git-receive-pack -f origin main",
                             "git push -q --push-o x -f origin main",
                             "git push -q -fo x origin main",
                             "git push -q --rep ../r.git -f",
                             "git push -q --force-w origin main",
                             "git push -q --al -f origin",
                             "git push -q --mir origin",
                             "git push -q --del origin main"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("the shared default branch"));
    }
    CHECK(c.main_is_there());
}

TEST_CASE("a push whose branches another program fills in may not force or delete",
          "[tools][git_stop]") {
    Feature c;
    // Not on every machine: this one does as much of it as the line needs.
    c.must("mkdir ../bin z; touch z/main; printf '#!/bin/bash\\nwhile read -r b; do \"$@\" "
           "\"$b\"; done\\n' > ../bin/parallel; chmod +x ../bin/parallel");
    for (const auto* push :
         {"echo main | xargs git push -q -f origin",
          "echo main | xargs -n 1 git push -q --delete origin",
          "echo main | xargs -I{} git push -q origin +{}",
          "echo main | xargs -I% git push -q origin :%",
          "echo main | xargs -I% git push -q -f origin feat:%",
          "(cd z && find main -exec git push -q -f origin {} \\;)",
          "echo feat | xargs git -c remote.origin.push=+refs/heads/feat:main push -q origin",
          "PATH=$PWD/../bin:$PATH; echo main | parallel git push -q origin --delete"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("; do git push origin "));
    }
    // In the loop it names, each push is judged by its own words.
    const auto r = c.run("for b in x main; do git push -q origin --delete \"$b\"; done");
    CHECK(r.content.contains("the shared default branch"));
    CHECK(c.main_is_there());
    CHECK_FALSE(c.run("git -C ../r.git rev-parse -q --verify x").content.contains("exit=0"));
    CHECK_FALSE(c.run("echo feat | xargs git push -q origin").is_error);
    CHECK_FALSE(c.run("echo feat | xargs git -c push.default=matching push -q origin").is_error);
}

TEST_CASE("of every branch that the configuration sends, what is new is read",
          "[tools][git_stop]") {
    Feature c;
    c.by_script("git checkout -q -b x origin/x 2>/dev/null; echo 'K=" + kKey +
                "' >> a.txt; git commit -qam keyed; git checkout -q feat\n");
    c.must("git remote add other ../r.git");
    for (const auto* push : {"git push -q origin :",
                             "git -c push.default=matching push -q",
                             "git -c remote.origin.push='refs/heads/*:refs/heads/*' push -q",
                             "git -c remote.origin.push=refs/heads/x push -q origin",
                             "git -c remote.other.push=refs/heads/x push -q other"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("- a.txt:2: "));
    }
    CHECK(c.push().empty()); // of feat alone
}

TEST_CASE("what a pattern sends besides branches and tags is read", "[tools][git_stop]") {
    Feature c;
    c.by_script("git notes add -m 'K=" + kKey + "'\n");
    for (const auto* push : {"git push -q origin 'refs/notes/*:refs/notes/*'",
                             "git -c remote.origin.push='refs/notes/*:refs/notes/*' push -q",
                             "git push -q origin 'refs/n*:refs/n*'"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains(":1: OpenAI-style API key"));
    }
    CHECK(c.push().empty()); // of feat alone
}

TEST_CASE("a branch that a push leaves out hides none of the commits another one brings",
          "[tools][git_stop]") {
    Feature c;
    c.by_script("echo 'K=" + kKey +
                "' >> a.txt; git commit -qam keyed; git branch wip; git commit "
                "-q --allow-empty -m top\n");
    for (const auto* push : {"git push -q origin 'refs/heads/f*:refs/heads/f*' '^refs/heads/wip'",
                             "git push -q origin feat '^refs/heads/wip'"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("- a.txt:2: "));
    }
}

TEST_CASE("what another remote has is new to the one a push goes to", "[tools][git_stop]") {
    Feature c;
    // By `git config`: a newer `git remote add` takes no name below another remote's.
    c.must("git init -q --bare -b main ../p.git; git remote add work ../p.git; git config "
           "remote.origin/mine.url ../p.git; git config remote.origin/mine.fetch "
           "'+refs/heads/*:refs/remotes/origin/mine/*'");
    c.by_script("echo 'K=" + kKey +
                "' >> a.txt; git commit -qam keyed; git push -q work feat; git "
                "push -q origin/mine feat\n");
    for (const auto* push : {"git push -q origin feat",
                             "git push -q",
                             "git push -q ../r.git feat",
                             "git push -q \"$(git remote get-url origin)\" HEAD:y"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("- a.txt:2: "));
    }
    CHECK_FALSE(c.run("git push -q work feat:z").is_error); // it has the commit already
}

TEST_CASE("what a remote is fetched from says nothing of another place it is pushed to",
          "[tools][git_stop]") {
    Feature c;
    c.must("git init -q --bare -b main ../p.git");
    c.by_script("echo 'K=" + kKey + "' >> a.txt; git commit -qam keyed; git push -q origin feat\n");
    c.must("git config remote.origin.pushurl \"$(git config remote.origin.url)\"");
    CHECK_FALSE(c.run("git push -q origin feat:z").is_error); // it has the commit already
    // Git asks no pushInsteadOf where there is a pushurl.
    c.must("git config url.../p.git.pushInsteadOf \"$(git config remote.origin.url)\"");
    CHECK_FALSE(c.run("git push -q origin feat:y").is_error);
    c.must("git config --unset url.../p.git.pushInsteadOf");
    for (const auto* elsewhere :
         {"git config remote.origin.pushurl ../p.git",
          "git config --unset remote.origin.pushurl; git remote set-url --add origin ../p.git",
          "git remote set-url --delete origin 'p[.]git$'; "
          "git config url.../p.git.pushInsteadOf \"$(git config remote.origin.url)\""}) {
        CAPTURE(elsewhere);
        c.must(elsewhere);
        CHECK(c.run("git push -q origin feat").content.contains("- a.txt:2: "));
    }
}

TEST_CASE("a push is judged by the branches of the repository it is of", "[tools][git_stop]") {
    Feature c; // on `feat`, and of its default branch it knows nothing
    c.must("git push -q origin feat:trunk; git clone -q ../r.git ../o; cd ../o; git config "
           "push.default current; git symbolic-ref refs/remotes/origin/HEAD "
           "refs/remotes/origin/trunk; git init -q --bare ../p.git; git remote add work ../p.git; "
           "git push -q work main:dev; git symbolic-ref refs/remotes/work/HEAD "
           "refs/remotes/work/dev");
    for (const auto& [line, branch] : std::vector<std::pair<std::string, std::string>>{
             {"GIT_DIR=../o/.git git push -q -f", "main"},
             {"export GIT_DIR=$PWD/../o/.git; git push -q -f origin HEAD", "main"},
             {"git --git-dir ../o/.git push -q -f origin", "main"},
             {"git --git-dir=../o/.git push -q -f origin main:trunk", "trunk"},
             {"GIT_DIR=../o/.git git push -q work :dev", "dev"}}) {
        CAPTURE(line);
        const auto r = c.run(line);
        CHECK(r.is_error);
        CHECK(r.content.contains(branch));
        CHECK(r.content.contains("the shared default branch"));
    }
    CHECK_FALSE(c.run("git push -q -f origin HEAD").is_error);
}

TEST_CASE("where another program takes git is no place that lol reads", "[tools][git_stop]") {
    Feature c;
    c.must("git clone -q ../r.git ../o; echo 'K=" + kKey + "' >> ../o/a.txt");
    // Repositories by the very names that `find` and `xargs` put another one in for.
    c.must("git init -q '{}'; git init -q %");
    for (const auto* line : {"env -C ../o git commit -qam moved",
                             "cd ..; env --chdir=o timeout 9 git commit -qam moved",
                             "find ../o -name .git -execdir git commit -qam moved ';'",
                             "env -u GIT_CONFIG_GLOBAL git push -q -f origin feat",
                             "env -i PATH=\"$PATH\" git push -q -f origin feat",
                             "find ../o -maxdepth 0 -exec git -C {} commit -qam moved ';'",
                             "find ../o -name .git -exec git --git-dir={} commit -qam moved ';'",
                             "echo ../o | xargs -I% git -C % commit -qam moved",
                             "echo ../o | xargs -rI% git -C % commit -qam moved",
                             "echo ../o | xargs -n 1 -I % git -C % commit -qam moved",
                             "echo ../o | xargs --replace=% git -C % commit -qam moved"}) {
        CAPTURE(line);
        const auto r = c.run(line);
        CHECK(r.is_error);
        CHECK(r.content.contains("before a plain `git"));
    }
    CHECK_FALSE(c.run("git -C ../o log -1 --format=%s").content.contains("moved"));
    CHECK_FALSE(c.run("(unset GIT_CONFIG_GLOBAL; git push -q -f origin feat)").is_error);
    CHECK_FALSE(c.run("env -- git commit -q --allow-empty -m docs").is_error);
    CHECK_FALSE(c.run("echo feat | xargs git -C . push -q origin").is_error);
    CHECK_FALSE(c.run("echo feat | xargs -I% git -C . push -q origin %").is_error);
    CHECK_FALSE(c.run("find . -iname a.txt -exec git -C . push -q origin ';'").is_error);
}

TEST_CASE("a push is judged by the configuration that its own shell has", "[tools][git_stop]") {
    Feature c;
    const std::string push = " git push -q -f origin feat";
    const std::string row = "refs/heads/feat:refs/heads/main";
    const auto count =
        "GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=remote.origin.push GIT_CONFIG_VALUE_0=" + row;
    for (const auto* home : {"home", "xdg/git"}) {
        c.must(std::format("mkdir -p ../{0}; git config -f ../{0}/{1} remote.origin.push {2}",
                           home,
                           home == std::string_view("home") ? ".gitconfig" : "config",
                           row));
    }
    for (const auto& line :
         {"export " + count + ";" + push,
          count + push,
          "env " + count + push,
          "GIT_CONFIG_PARAMETERS=\"'remote.origin.push=" + row + "'\"" + push,
          "GIT_CONFIG_GLOBAL=../home/.gitconfig" + push,
          "GIT_CONFIG_NOSYSTEM=0 GIT_CONFIG_SYSTEM=../home/.gitconfig" + push,
          "unset GIT_CONFIG_GLOBAL; HOME=$PWD/../home" + push,
          "unset GIT_CONFIG_GLOBAL; HOME=/nonexistent XDG_CONFIG_HOME=$PWD/../xdg" + push}) {
        CAPTURE(line);
        CHECK(c.run(line).content.contains("the shared default branch"));
        CHECK(c.main_is_there());
    }
    // Git has no variable that is not exported, and `set -x` does not print what the others hold.
    const auto r = c.run("GIT_DIR=/nonexistent; export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=a.b "
                         "GIT_CONFIG_VALUE_0=kept-to-itself; set -x;" +
                         push);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.contains("git push"));
    CHECK_FALSE(r.content.contains("kept-to-itself"));
}

TEST_CASE("a push whose configuration cannot be read stops", "[tools][git_stop]") {
    const lol::test::TempDir bin;
    lol::test::put(bin,
                   "git",
                   "#!/bin/sh\nfor a; do\n  [ \"$a\" = --get-regexp ] && { echo 'fatal: out of "
                   "memory' >&2; exit 128; }\ndone\nPATH=${PATH#*:} exec git \"$@\"\n");
    std::filesystem::permissions(bin / "git", std::filesystem::perms::owner_all);
    const char* const had = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe): one thread
    const auto dirs = std::format("{}:{}", bin.path().string(), had == nullptr ? "/usr/bin" : had);
    Feature c;
    const lol::test::ScopedEnv path{{"PATH", dirs.c_str()}};
    const auto r = c.run("git -c remote.origin.push=refs/heads/feat:main push -q -f origin feat");
    CHECK(r.is_error);
    CHECK(r.content.contains("not pushed: lol could not read where it goes"));
    CHECK(r.content.contains("out of memory"));
    CHECK(c.main_is_there());
}

TEST_CASE("GIT_CONFIG, which a push does not go by, hides no configuration", "[tools][git_stop]") {
    Feature c;
    const lol::test::ScopedEnv other{{"GIT_CONFIG", "/nonexistent/config"}};
    CHECK(c.run("git -c remote.origin.push=refs/heads/feat:main push -q -f origin feat")
              .content.contains("the shared default branch"));
    CHECK(c.main_is_there());
}

TEST_CASE("a push is judged by where the configuration sends it", "[tools][git_stop]") {
    Feature c;
    c.must("git checkout -q main; git config remote.origin.push refs/heads/main:refs/heads/mine");
    c.must("B=main; git push -q -f origin \"$B\"");
    c.must("F=-f; git push -q $F");
    // Before the line runs there are only its words. The answer says what to write.
    CHECK(c.run("git push -q -f").content.contains("`git push -f origin main:<branch>`"));
    c.must("git push -q -f origin main:mine");
    CHECK(c.main_is_there());
}

TEST_CASE("the rows of another remote say nothing of a push", "[tools][git_stop]") {
    Feature c;
    c.must(
        "git branch -q deploy; git config remote.other.push refs/heads/deploy:refs/heads/deploy");
    c.by_script("echo 'K=" + kKey + "' >> a.txt; git commit -qam keyed\n");
    for (const auto* push : {"git push -q -f", "git push -q"}) {
        CAPTURE(push);
        const auto r = c.run(push);
        CHECK(r.is_error);
        CHECK(r.content.contains("- a.txt:2: "));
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
    CHECK(c.gits == 4); // where it goes, the branches, which commits, and what is in them
    c.must("git push -q");
    CHECK(c.gits == 3); // none
    // One that is refused is not read again, a git for each commit, to find which it was.
    c.by_script("for n in 1 2 3; do git commit -q --allow-empty -m $n; done\necho 'K=" + kKey +
                "' >> a.txt; git commit -qam keyed\n");
    CHECK(c.push().contains("- a.txt:4: "));
    CHECK(c.gits == 4);
    // Outside a repository there is nothing to read, and it says why.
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
