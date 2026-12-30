#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace lol::guards;
using Words = std::vector<std::string>;

namespace {

Where repo_where() {
    return {.repo_root = "/r", .cwd = "/r"};
}

std::string message(const Verdict& v) {
    const auto* r = std::get_if<Redirect>(&v);
    return r == nullptr ? std::string() : r->message;
}

// A repo whose current branch is `branch` (for push checks that read .git/HEAD).
struct Repo {
    lol::test::TempDir dir;

    explicit Repo(std::string_view branch) {
        put(dir, ".git/HEAD", std::string("ref: refs/heads/") + std::string(branch) + "\n");
    }

    [[nodiscard]] Where where() const { return {.repo_root = dir.path(), .cwd = dir.path()}; }
};

} // namespace

// ---- worktree placement ------------------------------------------------------------------------

TEST_CASE("guards: a worktree outside .claude/worktrees is redirected", "[guards]") {
    const auto cmd = GENERATE(std::string("git worktree add ../repo-x -b feat/x"),
                              std::string("git worktree add /tmp/wt"),
                              std::string("cd /r && git worktree add wt -b x"),
                              std::string("git -C /r worktree add ../elsewhere"),
                              std::string("git worktree add .claude/worktrees"),
                              std::string("echo hi; git worktree add -b x ../sib main"),
                              std::string("bash -c 'git worktree add ../x'"));
    const auto v = inspect_command(cmd, repo_where());
    INFO(cmd);
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).find("git worktree add /r/.claude/worktrees/") != std::string::npos);
}

TEST_CASE("guards: the redirect names the branch given with -b", "[guards]") {
    const auto v = inspect_command("git worktree add ../repo-x -b feat/x", repo_where());
    CHECK(message(v).ends_with("git worktree add /r/.claude/worktrees/repo-x -b feat/x"));
}

TEST_CASE("guards: the redirect adds no -b, so an existing branch is checked out as asked",
          "[guards]") {
    // git names the branch after the destination's basename, which the redirect keeps; a -b
    // would make git refuse an existing, unchecked-out branch
    CHECK(message(inspect_command("git worktree add ../topic topic", repo_where()))
              .ends_with("git worktree add /r/.claude/worktrees/topic topic"));
    CHECK(message(inspect_command("git worktree add ../topic", repo_where()))
              .ends_with("git worktree add /r/.claude/worktrees/topic"));
}

TEST_CASE("guards: the redirect keeps the start point and flags", "[guards]") {
    const auto v = inspect_command("git worktree add ../topic main", repo_where());
    CHECK(message(v).ends_with("git worktree add /r/.claude/worktrees/topic main"));
    const auto w =
        inspect_command("git worktree add --detach '../my wt' v1.2 --reason x", repo_where());
    CHECK(message(w).ends_with("git worktree add '/r/.claude/worktrees/my wt' --detach v1.2 "
                               "--reason x"));
}

TEST_CASE("guards: the redirect keeps -C and quotes every word for the shell", "[guards]") {
    const auto v = inspect_command("git -C sub worktree add ../topic main", repo_where());
    CHECK(message(v).ends_with("git -C /r/sub worktree add /r/.claude/worktrees/topic main"));
    // an apostrophe in the destination cannot break out of the quoting
    const auto q = inspect_command(R"(git worktree add "../it's" -b x)", repo_where());
    CHECK(message(q).ends_with(R"(git worktree add '/r/.claude/worktrees/it'\''s' -b x)"));
    // another repository (-C outside this one) keeps its own layout
    CHECK(allowed(inspect_command("git -C /elsewhere worktree add ../x", repo_where())));
}

TEST_CASE("guards: a worktree by a variable that the line sets counts as where it leads",
          "[guards]") {
    const lol::test::TempDir dir;
    put(dir, ".git/HEAD", "ref: refs/heads/main\n");
    const auto root = std::filesystem::canonical(dir.path());
    const Where where{.repo_root = root, .cwd = root};
    for (const auto* runs :
         {"W=.claude/worktrees; git worktree add -q -b lol/x $W/x",
          "R=$(git rev-parse --show-toplevel); git -C . worktree add \"$R/.claude/worktrees/x\"",
          "git worktree add \"$(git rev-parse --show-toplevel)/.claude/worktrees/x\" -b x"}) {
        CAPTURE(runs);
        CHECK(allowed(inspect_command(runs, where)));
    }
    for (const auto* refused : {"W=..; git worktree add -b lol/x $W/x",
                                "git worktree add \"$W/x\"",
                                "git worktree add \"$(pwd)/../x\""}) {
        CAPTURE(refused);
        CHECK(message(inspect_command(refused, where)).contains("/.claude/worktrees/x"));
    }
    // Unquoted, what stands behind the `$(…)` is a word like in quotes.
    for (const auto* refused : {"git worktree add $(mktemp -d) main",
                                "git worktree add -b x $(mktemp -d)/x",
                                "git worktree add $(git rev-parse --show-toplevel)/../x"}) {
        CAPTURE(refused);
        CHECK(message(inspect_command(refused, where)).contains("worktrees live under"));
    }
    CHECK(allowed(inspect_command(
        "git worktree add $(git rev-parse --show-toplevel)/.claude/worktrees/x", where)));
    CHECK(allowed(inspect_command(
        "git -C \"$(git rev-parse --show-toplevel)\" worktree add .claude/worktrees/x", where)));
}

TEST_CASE("guards: the command a worktree is sent to runs as it is written there", "[guards]") {
    const lol::test::TempDir dir;
    put(dir, ".git/HEAD", "ref: refs/heads/main\n");
    put(dir, "sub/a", "");
    const auto root = std::filesystem::canonical(dir.path());
    const Where where{.repo_root = root, .cwd = root / "sub"};
    const auto there = (root / ".claude/worktrees").string();
    using Pair = std::pair<std::string_view, std::string>;
    for (const auto& [line, says] :
         {Pair{"git -C $(git rev-parse --show-toplevel) worktree add $(mktemp -d) main",
               std::format("git -C {} worktree add {}/work main", root.string(), there)},
          Pair{"git worktree add \"$(mktemp -d)/fix\" -b fix",
               std::format("git worktree add {}/fix -b fix", there)},
          Pair{"git worktree add ../../$(basename $PWD)-x main",
               std::format("Run the same command with {}/work as the destination.", there)},
          Pair{"git worktree add ../../x-$(date +%s) main",
               std::format("Run the same command with {}/x as the destination.", there)},
          Pair{"B=topic; git worktree add -b \"$B\" \"../../$B\" main",
               std::format("git worktree add {}/topic -b topic main", there)},
          Pair{"git worktree add -b \"$(whoami)-x\" ../../x",
               std::format("Run the same command with {}/x as the destination.", there)}}) {
        CAPTURE(line);
        CHECK(message(inspect_command(line, where)).ends_with(says));
        CHECK_FALSE(message(inspect_command(line, where)).contains("LOL_"));
    }
}

TEST_CASE("guards: worktrees under .claude/worktrees are allowed", "[guards]") {
    const auto cmd = GENERATE(std::string("git worktree add .claude/worktrees/x -b lol/x"),
                              std::string("git worktree add /r/.claude/worktrees/y"),
                              std::string("git -C /r worktree add .claude/worktrees/z -B z"),
                              std::string("git worktree list"),
                              std::string("git worktree remove ../old"));
    INFO(cmd);
    CHECK(allowed(inspect_command(cmd, repo_where())));
}

TEST_CASE("guards: worktree add outside any repo is git's business", "[guards]") {
    CHECK(allowed(inspect_command("git worktree add ../x", {.repo_root = {}, .cwd = "/tmp"})));
}

// ---- stash -----------------------------------------------------------------------------------

TEST_CASE("guards: every git stash form is refused", "[guards]") {
    const auto cmd = GENERATE(std::string("git stash"),
                              std::string("git stash pop"),
                              std::string("git stash push -m wip"),
                              std::string("git -c core.pager=cat stash drop"),
                              std::string("make && git stash"),
                              std::string("x=$(git stash push)"));
    INFO(cmd);
    const auto v = inspect_command(cmd, repo_where());
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).find("stash") != std::string::npos);
}

TEST_CASE("guards: the stash refusal names a way to run the code as it was", "[guards]") {
    // Seen twice: stashed for one test run on the old code, then popped.
    auto where = repo_where();
    where.scratch = "/r/tmp/lol";
    CHECK(message(inspect_command("git stash -q && npm test; git stash pop -q", where))
              .contains("`mkdir -p /r/tmp/lol/base && git archive HEAD | tar -x -C "
                        "/r/tmp/lol/base`"));
}

TEST_CASE("guards: words that only mention stash are fine", "[guards]") {
    const auto cmd = GENERATE(std::string("echo 'git stash'"),
                              std::string("grep -r stash src"),
                              std::string("git log --grep stash"));
    INFO(cmd);
    CHECK(allowed(inspect_command(cmd, repo_where())));
}

// ---- force-push to the default branch -----------------------------------------------------------

TEST_CASE("guards: force-push to main/master is refused", "[guards]") {
    const Repo repo("feature");
    const auto cmd = GENERATE(std::string("git push -f origin main"),
                              std::string("git push --force origin master"),
                              std::string("git push --force-with-lease origin main"),
                              std::string("git push origin +main"),
                              std::string("git push origin +HEAD:main"),
                              std::string("git push -uf origin refs/heads/main"),
                              std::string("git push origin feat:feat --force main"));
    INFO(cmd);
    const auto v = inspect_command(cmd, repo.where());
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).find("force-push") != std::string::npos);
}

TEST_CASE("guards: a bare force-push is refused only while on the default branch", "[guards]") {
    CHECK_FALSE(allowed(inspect_command("git push --force", Repo("main").where())));
    CHECK_FALSE(allowed(inspect_command("git push -f origin", Repo("master").where())));
    CHECK(allowed(inspect_command("git push --force", Repo("feat/x").where())));
}

TEST_CASE("guards: a forced push of every branch is refused from any branch", "[guards]") {
    const Repo repo("feat/x");
    const auto cmd = GENERATE(std::string("git push --force --all origin"),
                              std::string("git push -f --mirror"),
                              std::string("git push --branches --force-with-lease origin"));
    INFO(cmd);
    const auto v = inspect_command(cmd, repo.where());
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).find("force-push to main") != std::string::npos);
    CHECK(allowed(inspect_command("git push --all origin", repo.where())));
}

TEST_CASE("guards: the default branch is the one the remote names, whatever it is called",
          "[guards]") {
    const Repo repo("trunk");
    CHECK(allowed(inspect_command("git push --force", repo.where()))); // nobody says so yet
    put(repo.dir, ".git/refs/remotes/origin/HEAD", "ref: refs/remotes/origin/trunk\n");
    for (const auto* line : {"git push --force",
                             "git push -f origin x:trunk",
                             "git push origin --delete trunk",
                             "git push -f origin main"}) {
        CAPTURE(line);
        CHECK_FALSE(allowed(inspect_command(line, repo.where())));
    }
    CHECK(allowed(inspect_command("git push -f origin feat/x", repo.where())));
}

TEST_CASE("guards: a mirror push is forceful without -f", "[guards]") {
    const Repo repo("feat/x");
    const auto v = inspect_command("git push --mirror origin", repo.where());
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).find("force-push to main") != std::string::npos);
}

TEST_CASE("guards: ordinary and feature-branch pushes are allowed", "[guards]") {
    const Repo repo("main");
    const auto cmd = GENERATE(std::string("git push origin main"),
                              std::string("git push -u origin feat/x"),
                              std::string("git push --force origin feat/x"),
                              std::string("git push origin +feat/x"),
                              std::string("git push --force-if-includes origin main"),
                              std::string("git push -o ci.skip origin main"));
    INFO(cmd);
    CHECK(allowed(inspect_command(cmd, repo.where())));
}

// ---- poll loops --------------------------------------------------------------------------------

TEST_CASE("guards: poll loops get the background advice", "[guards]") {
    const auto cmd =
        GENERATE(std::string("while true; do curl -s localhost:3000 && break; sleep 2; done"),
                 std::string("until gh pr checks 3; do sleep 30; done"),
                 std::string("for ((;;)); do make check && break; sleep 10; done"),
                 std::string("watch -n 5 kubectl get pods"),
                 std::string("while :\ndo\n  sleep 5\ndone"),
                 std::string("while sleep 5; do make check && break; done"),
                 std::string("if true; then while true; do sleep 1; done; fi"),
                 std::string("while true; do for i in 1 2; do sleep 1; done; done"));
    INFO(cmd);
    const auto v = inspect_command(cmd, repo_where());
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).find("background:true") != std::string::npos);
}

TEST_CASE("guards: loops without sleep, and a lone sleep, are fine", "[guards]") {
    const auto cmd = GENERATE(std::string("for f in *.cpp; do clang-format -i $f; done"),
                              std::string("sleep 1 && make"),
                              std::string("while read l; do echo $l; done < f"),
                              std::string("echo 'while true; do sleep 1; done'"),
                              std::string("echo for sleep done"),
                              std::string("printf '%s' while; echo sleep; echo done"),
                              std::string("for f in a; do echo $f; done; sleep 1; "
                                          "for g in b; do echo $g; done"),
                              // A loop with an end of its own.
                              std::string("for i in $(seq 1 50); do make check && break; sleep "
                                          "10; done"),
                              std::string("for ((i=0;i<30;i++)); do curl -s x && break; sleep "
                                          "1; done"),
                              std::string("for a in $(ls); do for b in 2; do echo; done; sleep "
                                          "3; done"),
                              std::string("while IFS= read -r f; do echo \"$f\"; sleep 0.1; "
                                          "done < list"));
    INFO(cmd);
    CHECK(allowed(inspect_command(cmd, repo_where())));
}

// ---- here-documents are data
// ---------------------------------------------------------------------

TEST_CASE("guards: a here-document body is never read as commands", "[guards]") {
    const auto cmd = GENERATE(
        std::string(
            "cat > notes.md <<'EOF'\nNever run:\ngit stash\ngit push --force origin main\nEOF"),
        std::string("cat <<-EOF > a.txt\n\tgit stash\n\tEOF\necho done"),
        std::string("cat <<\"END\" >x\nwhile true; do sleep 1; done\nEND"));
    INFO(cmd);
    CHECK(allowed(inspect_command(cmd, repo_where())));
}

TEST_CASE("guards: commands after a here-document are still checked", "[guards]") {
    const auto v =
        inspect_command("cat > a.txt <<EOF\nhello\nEOF\ngit stash push -m x", repo_where());
    CHECK_FALSE(allowed(v));
    CHECK(allowed(inspect_command("cat <<<'git stash'", repo_where()))); // a here-string is data
    // a here-string is one operator, never a here-document: the next line is still a command
    CHECK_FALSE(allowed(inspect_command("cat <<<word\ngit stash", repo_where())));
    CHECK(git_stops("tr a b <<<x\ngit commit -m y").programs == Words{"git"});
}

// ---- the shell stops before git commits or pushes ---------------------------------------------

TEST_CASE("guards: a line stops at its commits and pushes, by the word that runs them",
          "[guards]") {
    struct Row {
        std::string_view command;
        Words programs{};
        bool in_shells = false;
    };

    for (const auto& row : {
             Row{.command = "git checkout -b x && git add -A && git commit -m x && git push",
                 .programs = {"git"}},
             Row{.command = "make | tee log; (cd $X && git commit -am y) | tail",
                 .programs = {"git"}},
             Row{.command = "for f in a b; do git commit -m x; done", .programs = {"git"}},
             Row{.command = "if ! git push; then git pull; fi", .programs = {"git"}},
             Row{.command = "while git push; do :; done", .programs = {"git"}},
             Row{.command = "GIT_DIR=x git --git-dir y -c a=b commit", .programs = {"git"}},
             Row{.command = "time git -C \"$d\" push origin main", .programs = {"git"}},
             Row{.command = "timeout 60 git commit -m x; git push", .programs = {"git", "timeout"}},
             Row{.command = "nohup git push &", .programs = {"nohup"}},
             Row{.command = "heavy git push", .programs = {"heavy"}},
             Row{.command = "ls | xargs git commit -m x", .programs = {"xargs"}},
             Row{.command = "/usr/bin/git push", .programs = {"/usr/bin/git"}},
             Row{.command = "eval \"git commit -m x\"", .programs = {"git"}},
             Row{.command = "bash -lc 'cd x && git commit -m y'",
                 .programs = {"git"},
                 .in_shells = true},
             Row{.command = "timeout 9 bash -c 'git push'", .programs = {"git"}, .in_shells = true},
             Row{.command = "bash <<'EOF'\ngit push\nEOF", .programs = {"git"}, .in_shells = true},
             // An option's own word is not the line that `-c` gives.
             Row{.command = "bash -euo pipefail -c 'make && git push'",
                 .programs = {"git"},
                 .in_shells = true},
             Row{.command = "timeout 60 bash -o pipefail +O extglob -c 'git commit -m x'",
                 .programs = {"git"},
                 .in_shells = true},
             // In double quotes the shell runs a substitution all the same.
             Row{.command = "out=\"$(git push -u origin HEAD 2>&1)\"", .programs = {"git"}},
             Row{.command = "if out=\"$(git commit -qm wip 2>&1)\"; then echo ok; fi",
                 .programs = {"git"}},
             Row{.command = "echo \"pushed: $(git push | tail -1)\"", .programs = {"git"}},
             Row{.command = "echo \"a `git push` b\"", .programs = {"git"}},
             Row{.command = "echo \"$(cd x && echo \"(: $(git push)\")\"", .programs = {"git"}},
             Row{.command = "echo \"$(bash -c 'git push')\"",
                 .programs = {"git"},
                 .in_shells = true},
             Row{.command = "cat > log <<EOF\n$(git push)\nEOF", .programs = {"git"}},
             Row{.command = "m=x; out=\"$(git commit -m \"$m\")\"", .programs = {"git"}},
             Row{.command = "n=$((1<<3))\ngit push", .programs = {"git"}},
             Row{.command = "n=\"$((cd x && git push) | wc -l) $(((1+2)*3))\"",
                 .programs = {"git"}},
             Row{.command = "echo \"$(cat <<'EOF'\nit's )\nEOF\n)\"; git push",
                 .programs = {"git"}},
             // Neither a here-string nor the `)` of a `case` ends one early.
             Row{.command = "n=\"$(jq -r .x <<< \"$j\" |\n head -1)\"; out=\"$(git push 2>&1)\"",
                 .programs = {"git"}},
             Row{.command = "out=\"$(while read -r f; do\n git add \"$f\"\ndone <<< \"$files\"\n"
                            "git commit -m wip)\"",
                 .programs = {"git"}},
             Row{.command = "msg=\"$(case \"$b\" in main) echo no;; *) git push;; esac)\"",
                 .programs = {"git"}},
             Row{.command =
                     "msg=\"$(if a; then case $b in\n (x) b=$(c) ;;\n y|z) (d) ;;\nesac; fi\n"
                     "git push)\"",
                 .programs = {"git"}},
             Row{.command = "a=\"$(echo just in case)\"; b=\"$(git push)\"", .programs = {"git"}},
             Row{.command = "a=\"$(grep -c case; ls esac)\"; b=\"$(git push)\"",
                 .programs = {"git"}},
             Row{.command = "echo \"\\$(git push)\"; echo '$(git push)'"},
             Row{.command = "echo \"$(git status) $((1 << 3))\""},
             Row{.command = "cat > a.sh <<'EOF'\nout=\"$(git push)\"\nEOF"},
             // Neither, or only the words of one.
             Row{.command = "git status && git log --grep commit"},
             Row{.command = "git stash push -m commit"},
             Row{.command = "echo git commit; grep -rn 'git push' ."},
             Row{.command = "cat > a.sh <<'EOF'\ngit push\nEOF"},
             Row{.command = "bash -c 'git status'"},
             Row{.command = "# git commit -m x"},
         }) {
        CAPTURE(row.command);
        const auto stops = git_stops(row.command);
        CHECK(stops.refusal.empty());
        CHECK(stops.programs == row.programs);
        CHECK(stops.in_shells == row.in_shells);
    }
}

TEST_CASE("guards: substitutions without an end are read in one pass", "[guards]") {
    const auto many = [](std::string_view piece, std::size_t times) {
        std::string out;
        for (std::size_t k = 0; k < times; ++k) {
            out += piece;
        }
        return out;
    };
    const auto started = std::chrono::steady_clock::now();
    for (const auto& line : {many("\"$(", 40), // each level read twice: 2^40 steps
                             many("\"$(", 20'000),
                             "echo \"" + many("$(cat <<X\n", 50'000),
                             "echo \"" + many("$((", 100'000),
                             "echo \"" + many("$(it's ", 50'000),
                             "cat <<EOF\n" + many("$(it's `", 50'000) + "\nEOF",
                             "echo \"" + many("$(", 100'000) + many(")", 100'000)}) {
        CAPTURE(line.size());
        CHECK(git_stops("git push\n" + line).programs == Words{"git"});
    }
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(20));
}

TEST_CASE("guards: a commit the shell cannot stop at is refused with the way out", "[guards]") {
    for (const auto* line : {"sh -c 'git commit -m x'",
                             "make && zsh -c 'git push'",
                             "sh <<'EOF'\ngit push\nEOF",
                             "bash -c '/usr/bin/git push'",
                             "sudo bash -c 'git push'"}) {
        CAPTURE(line);
        CHECK(git_stops(line).refusal.contains("Run that line itself"));
    }
    for (const auto* line :
         {"command git push", "exec git commit -m x", "\"$GIT\" log; exec git push"}) {
        CAPTURE(line);
        CHECK(git_stops(line).refusal.contains("Run plain `git …`"));
    }
}

TEST_CASE("guards: what a commit takes, by its words", "[guards]") {
    using Paths = std::vector<std::filesystem::path>;
    const auto read = [](const Words& words) { return read_git(words, "/r"); };
    const auto scope = [&read](Words args) {
        args.insert(args.begin(), {"git", "commit"});
        return read(args).scope;
    };
    CHECK(scope({}) == CommitScope::staged);
    CHECK(scope({"-m", "add -a flag"}) == CommitScope::staged);
    CHECK(scope({"-ma"}) == CommitScope::staged);
    CHECK(scope({"-S0xabcd1234", "-m", "update"}) == CommitScope::staged);
    CHECK(scope({"--author", "A <a@b>", "-m", "x"}) == CommitScope::staged);
    CHECK(scope({"-m", "x", "--"}) == CommitScope::staged);
    CHECK(scope({"-am", "wip"}) == CommitScope::all);
    CHECK(scope({"--all", "-m", "x"}) == CommitScope::all);
    // Paths take the working tree, not the index.
    CHECK(scope({"-m", "update", "--", "a.txt"}) == CommitScope::all);
    CHECK(scope({"-m", "update", "a.txt"}) == CommitScope::all);
    CHECK(scope({"--only", "-m", "x"}) == CommitScope::all);
    CHECK(scope({"-i", "-m", "x"}) == CommitScope::all);
    CHECK(scope({"--pathspec-from-file=list", "-m", "x"}) == CommitScope::all);
    CHECK(read({"xargs", "git", "commit", "-m", "x"}).scope == CommitScope::all);

    const auto one = read({"timeout",
                           "60",
                           "git",
                           "-C",
                           "sub",
                           "-c",
                           "a=b",
                           "commit",
                           "-qm",
                           "x",
                           "--trailer=By: me",
                           "-F",
                           "msg",
                           "--file=/m",
                           "-F-"});
    CHECK(one.git == Words{"git", "-C", "sub", "-c", "a=b"});
    CHECK(one.message == "x\nBy: me\n");
    CHECK(one.files == Paths{"/r/sub/msg", "/m"});
    CHECK(one.reads_input);
    CHECK_FALSE(read({"git", "commit", "-m", "-F", "-"}).reads_input);
    CHECK(read({"git", "commit", "-F", "/dev/stdin"}).reads_input);
    CHECK(read({"git", "log", "commit"}).git.empty());
    CHECK(read({"git"}).git.empty());
}

TEST_CASE("guards: what a push sends, by its words", "[guards]") {
    const auto revs = [](Words args) {
        args.insert(args.begin(), {"git", "push"});
        const auto ask = read_git(args, "/r");
        CHECK(ask.git == Words{"git"});
        CHECK(ask.scope == CommitScope::none);
        return ask.revs;
    };
    CHECK(revs({}) == Words{"HEAD"});
    CHECK(revs({"-u", "origin"}) == Words{"HEAD"});
    CHECK(revs({"--force-with-lease", "origin", "HEAD:x", "+a:b", "c"}) == Words{"HEAD", "a", "c"});
    CHECK(revs({"-o", "ci.skip", "origin", "x"}) == Words{"x"});
    CHECK(revs({"origin", "tag", "v1"}) == Words{"v1"});
    CHECK(revs({"--tags"}) == Words{"--glob=refs/tags/*", "HEAD"});
    CHECK(revs({"--all"}) == Words{"--glob=refs/heads/*"});
    CHECK(revs({"--mirror", "origin"}) == Words{"--glob=refs/*"});
    CHECK(revs({"origin", "refs/heads/*:refs/heads/*"}) == Words{"--glob=refs/heads/*"});
    // The names come from another command.
    const Words everything{"--branches", "--tags"};
    CHECK(read_git(Words{"xargs", "-n1", "git", "push", "origin"}, "/r").revs == everything);
    CHECK(read_git(Words{"timeout", "9", "xargs", "-I{}", "git", "push", "origin", "{}"}, "/r")
              .revs == everything);
    // These send no commit.
    CHECK(revs({"origin", ":gone"}).empty());
    CHECK(revs({"origin", "--delete", "gone"}).empty());
    CHECK(revs({"--dry-run"}).empty());
}

// ---- secrets ------------------------------------------------------------------------------------

namespace {

std::string diff_adding(std::string_view file, std::string_view line) {
    return std::string("diff --git a/") + std::string(file) + " b/" + std::string(file) +
           "\nindex 1..2 100644\n--- a/" + std::string(file) + "\n+++ b/" + std::string(file) +
           "\n@@ -1,2 +1,3 @@\n keep\n+" + std::string(line) + "\n keep\n";
}

} // namespace

TEST_CASE("guards: secrets in added lines are found with file:line and no value", "[guards]") {
    struct Row {
        std::string line;
        std::string kind;
    };

    // Each fake key is split across two literals so the public-tree scan never sees a key shape.
    const auto row =
        GENERATE(Row{"key = \"sk-"
                     "ant-api03-Xy7Kp2mQ9vB4nR8tL1wZ6cF3\"",
                     "Anthropic API key"},
                 Row{"OPENAI_API_KEY=sk-"
                     "proj-4fH8kL2mN9pQ3rS7tV1wX5yZ",
                     "OpenAI-style API key"},
                 Row{"export K=sk-or-v1-a83b5c71d9e24f6a8b0c2d4e6f80a1b3", "OpenRouter API key"},
                 Row{"token: mar_live_9aB3cD5eF7gH1jK2", "live API key"},
                 Row{"GH=gh"
                     "p_1a2B3c4D5e6F7g8H9i0J1k2L3m4N5o6P7q8R",
                     "GitHub token"},
                 Row{"pat = github_"
                     "pat_11ABCDEFG0123456789_abcdefXYZ",
                     "GitHub token"},
                 Row{"aws_access_key_id = AK"
                     "IAIOSFODNN7EXAMPL3",
                     "AWS access key id"},
                 Row{"slack: xo"
                     "xb-1234567890-abcdefghij",
                     "Slack token"},
                 Row{"k = \"-----BEGIN OPENSSH "
                     "PRIVATE KEY-----\\nb3BlbnNzaC1rZXktdjEAAAAABG5vbmUAAAAEbm9uZQAAAAAAAAAB\"",
                     "PEM private key"},
                 Row{"stripe = sk_"
                     "live_4eC39HqLyjWDarjtT1zdp7dc9Xz2",
                     "Stripe secret key"},
                 Row{"maps: AI"
                     "zaSyD3x9Fq0hK2mN8pL4tR7wB1cV6zX5yJ0uE",
                     "Google API key"},
                 Row{"//gitlab.com/:_authToken=glp"
                     "at-x7Kp2mQ9vB4nR8tL1wZ6",
                     "GitLab token"},
                 Row{"//registry.npmjs.org/:_authToken=np"
                     "m_a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8",
                     "npm token"});
    INFO(row.line);
    const auto hits = scan_diff(diff_adding("src/config.py", row.line));
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].file == "src/config.py");
    CHECK(hits[0].line == 2);
    CHECK(hits[0].kind == row.kind);
    const auto v = check_commit_diff(diff_adding("src/config.py", row.line));
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).find("src/config.py:2") != std::string::npos);
    CHECK(message(v).find(".gitignore") != std::string::npos);
    CHECK(message(v).find(row.line.substr(row.line.size() - 6)) == std::string::npos);
}

TEST_CASE("guards: a key right behind an escaped line break is a key", "[guards]") {
    // As JSON has it, JSON in JSON, and a string in source.
    const auto* const escape = GENERATE("\\n", "\\r", "\\t", "\\\\n", "\\r\\n");
    const auto line = std::format(
        "{{\"note\": \"token:{}gh{}\"}}", escape, "p_1a2B3c4D5e6F7g8H9i0J1k2L3m4N5o6P7q8R");
    INFO(line);
    const auto hits = scan_diff(diff_adding("notes.json", line));
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().kind == "GitHub token");
    CHECK_FALSE(allowed(check_commit_diff(diff_adding("notes.json", line))));
}

TEST_CASE("guards: key-looking text that is not a key passes", "[guards]") {
    const auto line =
        GENERATE(std::string("docs: set OPENAI_API_KEY=sk-..."),
                 std::string("example: sk-xxxxxxxxxxxxxxxxxxxxxxxxxxxx"),
                 std::string("const prefix = \"ghp_\";"),
                 std::string("name: task-runner-sk-helper-module-for-docs"),
                 std::string("path: C:\\new\\task-runner-4-helper-module-for-docs"),
                 std::string("-----BEGIN PUBLIC KEY-----"),
                 std::string("AKIA is the AWS prefix"),
                 // AWS's own documented example key
                 std::string("aws_access_key_id = AK") + "IAIOSFODNN7EXAMPLE",
                 // a parser's constant: a header, no key after it
                 std::string("const kBegin = \"-----BEGIN RSA ") + "PRIVATE KEY-----\";");
    INFO(line);
    CHECK(scan_diff(diff_adding("README.md", line)).empty());
    CHECK(allowed(check_commit_diff(diff_adding("README.md", line))));
}

TEST_CASE("guards: removed secrets and context lines are not hits", "[guards]") {
    const std::string diff =
        "diff --git a/a.env.py b/a.env.py\n--- a/a.env.py\n+++ b/a.env.py\n@@ -1,2 +1,1 @@\n"
        " AK"
        "IAIOSFODNN7EXAMPL3\n-sk-"
        "ant-api03-Xy7Kp2mQ9vB4nR8tL1wZ6cF3\n";
    CHECK(scan_diff(diff).empty());
}

TEST_CASE("guards: a C-quoted .env path is still a .env", "[guards]") {
    const std::string diff = "diff --git \"a/caf\\303\\251/.env\" \"b/caf\\303\\251/.env\"\n"
                             "new file mode 100644\n"
                             "--- /dev/null\n"
                             "+++ \"b/caf\\303\\251/.env\"\n"
                             "@@ -0,0 +1 @@\n"
                             "+TOKEN=plain\n";
    const auto hits = scan_diff(diff);
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().file == "caf\xc3\xa9/.env");
    CHECK(hits.front().kind == ".env file");
}

namespace {

std::string diff_new_file(std::string_view file, std::string_view line) {
    return std::format("diff --git a/{0} b/{0}\nnew file mode 100644\nindex 0000000..1234567\n"
                       "--- /dev/null\n+++ b/{0}\n@@ -0,0 +1 @@\n+{1}\n",
                       file,
                       line);
}

} // namespace

TEST_CASE("guards: a newly added .env is a hit, examples are not", "[guards]") {
    CHECK(scan_diff(diff_new_file(".env", "DEBUG=1")).size() == 1);
    CHECK(scan_diff(diff_new_file("app/.env.production", "DEBUG=1")).size() == 1);
    CHECK(scan_diff(diff_new_file(".env.example", "API_KEY=")).empty());
    CHECK(scan_diff(diff_new_file(".env.sample", "API_KEY=")).empty());
    CHECK(scan_diff(diff_new_file(".env.test", "DATABASE_URL=postgres://localhost/t")).empty());
    // One git already has is judged by what is added to it (GF10): a way out exists.
    CHECK(scan_diff(diff_adding(".env", "DEBUG=1")).empty());
    CHECK(scan_diff(diff_adding("app/.env.production",
                                "API_KEY=sk-"
                                "proj-4fH8kL2mN9pQ3rS7tV1wX5yZ"))
              .size() == 1);
    // an empty new .env has no hunk at all
    CHECK(scan_diff("diff --git a/.env b/.env\nnew file mode 100644\nindex 0000000..e69de29\n")
              .size() == 1);
    // deleting .env from git is the fix, not a leak
    CHECK(
        scan_diff("diff --git a/.env b/.env\ndeleted file mode 100644\n--- a/.env\n+++ /dev/null\n"
                  "@@ -1 +0,0 @@\n-X=1\n")
            .empty());
}

TEST_CASE("guards: line numbers follow hunks; '--' and '++' content is not a header", "[guards]") {
    const std::string diff = "diff --git a/q.sql b/q.sql\n--- a/q.sql\n+++ b/q.sql\n"
                             "@@ -10,3 +20,4 @@\n ctx\n--- old sql comment\n+++ new sql comment\n"
                             "+AK"
                             "IAIOSFODNN7EXAMPL3\n ctx\n";
    const auto hits = scan_diff(diff);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].file == "q.sql");
    CHECK(hits[0].line == 22);
}

// ---- root clutter ---------------------------------------------------------------------------

TEST_CASE("guards: scratch files at the repo root go to tmp/lol", "[guards]") {
    const lol::test::TempDir repo;
    const Where where{.repo_root = repo.path(), .cwd = repo.path()};
    const auto name = GENERATE(std::string("build.log"),
                               std::string("notes.md"),
                               std::string("NOTES-today.md"),
                               std::string("out.txt"),
                               std::string("output.json"),
                               std::string("scratch.cpp"),
                               std::string("tmp1.txt"),
                               std::string("debug_dump.txt"));
    INFO(name);
    const auto r = redirect_write(repo.path() / name, where);
    REQUIRE(r.has_value());
    const auto redirected = r.value_or(WriteRedirect{});
    CHECK(redirected.path == repo.path() / "tmp" / "lol" / name);
    CHECK(redirected.note.find("tmp/lol") != std::string::npos);
}

TEST_CASE("guards: real files, subdirs, existing files and non-repos are written as asked",
          "[guards]") {
    const lol::test::TempDir repo;
    const Where where{.repo_root = repo.path(), .cwd = repo.path()};
    CHECK_FALSE(redirect_write(repo.path() / "README.md", where));
    CHECK_FALSE(redirect_write(repo.path() / "outline.md", where));
    CHECK_FALSE(redirect_write(repo.path() / "logs" / "app.log", where));
    CHECK_FALSE(redirect_write(repo.path() / "tests" / "test_x.py", where));
    put(repo, "notes.md", "tracked notes");
    CHECK_FALSE(redirect_write(repo.path() / "notes.md", where));
    CHECK_FALSE(redirect_write("/elsewhere/out.txt", {.repo_root = {}, .cwd = "/elsewhere"}));
}

// ---- gate loosening ------------------------------------------------------------------------

TEST_CASE("guards: loosened gates are flagged with file:line", "[guards]") {
    struct Row {
        std::string line;
        std::string what;
    };

    const auto row = GENERATE(Row{"// eslint-disable-next-line no-console", "eslint-disable"},
                              Row{"import os  # noqa: F401", "# noqa"},
                              Row{"int x; // NOLINT", "NOLINT"},
                              Row{"// @ts-ignore", "@ts-ignore"},
                              Row{"#[allow(dead_code)]", "#[allow"},
                              Row{"it.skip('flaky', () => {})", ".skip"},
                              Row{"describe.only('x', () => {})", ".only"},
                              Row{"@pytest.mark.skip(reason='later')", "pytest skip"},
                              Row{"@pytest.mark.xfail", "xfail"},
                              Row{"    t.Skip(\"later\")", "t.Skip"},
                              Row{"#[ignore]", "#[ignore]"},
                              Row{"    SKIP(\"needs network\");", "SKIP"});
    INFO(row.line);
    const auto l = loosened(diff_adding("src/x.test.ts", row.line));
    REQUIRE(l.size() == 1);
    CHECK(l[0].file == "src/x.test.ts");
    CHECK(l[0].line == 2);
    CHECK(l[0].what.find(row.what) != std::string::npos);
    CHECK(row.line.ends_with(l[0].text)); // trimmed: tells two of a kind apart
    CHECK_FALSE(l[0].text.starts_with(' '));
}

TEST_CASE("guards: what skips a test is one only in a test file", "[guards]") {
    for (const auto* page : {"  const rows = await users.find({}).skip(page * 20).limit(20);",
                             "exit(xit(3));",
                             "SKIP(chars);"}) {
        CAPTURE(page);
        CHECK(loosened(diff_adding("api/list.js", page)).empty());
        CHECK(loosened(diff_adding("api/latest.js", page)).empty());
        CHECK(loosened(diff_adding("testimonials/special.js", page)).empty());
    }
    // A lint rule is off wherever it stands, and Rust tests stand beside the code.
    CHECK(loosened(diff_adding("api/list.js", "// eslint-disable-line")).size() == 1);
    CHECK(loosened(diff_adding("src/lib.rs", "#[ignore]")).size() == 1);
    for (const auto* file : {"tests/a.js",
                             "a.spec.ts",
                             "a_test.go",
                             "__tests__/a.js",
                             "Tests/CalcTests.swift",
                             "src/CalcTest.java",
                             "test/calc.bats",
                             "cypress/e2e/login.cy.ts",
                             "spec/a_spec.rb",
                             "testdata/a.js",
                             "conftest.py"}) {
        CAPTURE(file);
        CHECK(loosened(diff_adding(file, "it.skip('x')")).size() == 1);
    }
}

TEST_CASE("guards: lowering a coverage floor is flagged, raising it is not", "[guards]") {
    const std::string lower =
        "diff --git a/pyproject.toml b/pyproject.toml\n--- a/pyproject.toml\n"
        "+++ b/pyproject.toml\n@@ -5,1 +5,1 @@\n-fail_under = 90\n+fail_under = 75\n";
    const auto l = loosened(lower);
    REQUIRE(l.size() == 1);
    CHECK(l[0].what.find("coverage floor lowered") != std::string::npos);
    CHECK(l[0].line == 5);
    const std::string raise =
        "diff --git a/jest.config.js b/jest.config.js\n--- a/jest.config.js\n"
        "+++ b/jest.config.js\n@@ -3,1 +3,1 @@\n-    branches: 70,\n+    branches: 80,\n";
    CHECK(loosened(raise).empty());
}

TEST_CASE("guards: a floor taken out is one lowered, a plain number is none", "[guards]") {
    const auto told = [](std::string_view file, std::string_view lines) {
        return loosened(std::format("diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n"
                                    "@@ -5,3 +5,3 @@\n{1}",
                                    file,
                                    lines));
    };
    const auto gone = told("pyproject.toml", "-fail_under = 80\n");
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].what == "coverage floor removed (fail_under 80)");
    CHECK(gone[0].line == 5);
    CHECK(told("vitest.config.ts", "-      lines: 80,\n").size() == 1);
    // Moved, or raised.
    CHECK(told("pyproject.toml", "-fail_under = 80\n+fail_under = 80\n").empty());
    CHECK(told("pyproject.toml", "+fail_under = 90\n-fail_under = 80\n").empty());
    // A page's length, a doc, a test's own text.
    for (const auto* file : {"src/page.py", "src/invite.ts", "config.json"}) {
        CAPTURE(file);
        CHECK(told(file, "-lines = 100\n+lines = 50\n").empty());
        CHECK(told(file, "-lines = 100\n").empty());
    }
    // Moved up the file and lowered on the way; the lines stand in the diff the other way round.
    const auto up = loosened("diff --git a/pyproject.toml b/pyproject.toml\n--- a/pyproject.toml\n"
                             "+++ b/pyproject.toml\n@@ -2,0 +3 @@\n+fail_under = 75\n"
                             "@@ -40 +40,0 @@\n-fail_under = 90\n");
    REQUIRE(up.size() == 1);
    CHECK(up[0].what == "coverage floor lowered (fail_under 90 → 75)");
    CHECK(up[0].line == 3);
    // One of two under the same key: each is held against the one that stands where it stood.
    const auto two = [](int first, int second) {
        return loosened(std::format("diff --git a/jest.config.js b/jest.config.js\n"
                                    "--- a/jest.config.js\n+++ b/jest.config.js\n"
                                    "@@ -4,0 +5 @@\n+  lines: {},\n"
                                    "@@ -20 +21 @@\n-  lines: 80,\n+  lines: {},\n",
                                    first,
                                    second));
    };
    // Every floor of a line, and Jest's negative ones: at most so many uncovered.
    CHECK(
        told("vitest.config.ts",
             "-thresholds: { branches: 80, lines: 90 }\n+thresholds: { branches: 80, lines: 50 }\n")
            .size() == 1);
    CHECK(told("jest.config.js", "-  lines: -1,\n+  lines: -10,\n").size() == 1);
    CHECK(told("jest.config.js", "-  lines: -10,\n+  lines: -1,\n").empty());
    CHECK(two(50, 85).empty());
    CHECK(two(90, 75).size() == 1);
    // Lowered two lines further up, and another one comes in far below.
    const auto near = loosened("diff --git a/jest.config.js b/jest.config.js\n"
                               "--- a/jest.config.js\n+++ b/jest.config.js\n"
                               "@@ -17,0 +18 @@\n+  lines: 75,\n@@ -20 +20,0 @@\n-  lines: 90,\n"
                               "@@ -60,0 +60 @@\n+  lines: 95,\n");
    REQUIRE(near.size() == 1);
    CHECK(near[0].line == 18);
    CHECK(told("README.md", "-Run it with --cov-fail-under=80\n").empty());
    CHECK(told("tests/test_gate.py", "-text = 'fail_under = 80'\n").empty());
}

TEST_CASE("guards: every coverage floor a diff moves is known, up or down", "[guards]") {
    using lol::guards::FloorMove;
    const auto piece = [](std::string_view file, std::string_view lines) {
        return std::format(
            "diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n@@ -5,3 +5,3 @@\n{1}", file, lines);
    };
    LooseningScanner scanner;
    CHECK(scanner.floors().empty());
    scanner.feed(piece("pyproject.toml", "-fail_under = 80\n+fail_under = 90\n"));
    scanner.feed(
        piece("jest.config.js",
              "-  lines: 80, branches: 70,\n+  lines: 75, functions: 60, branches: 70,\n"));
    scanner.feed(piece("setup.cfg", "-fail_under = 50\n"));
    CHECK(scanner.finish().size() == 2); // the rows are the lowered one and the one taken out
    const std::vector<FloorMove> moves{
        {.file = "pyproject.toml", .key = "fail_under", .line = 5, .was = 80, .now = 90},
        {.file = "jest.config.js", .key = "lines", .line = 5, .was = 80, .now = 75},
        {.file = "jest.config.js", .key = "functions", .line = 5, .was = {}, .now = 60},
        {.file = "setup.cfg", .key = "fail_under", .line = 5, .was = 50, .now = {}}};
    CHECK(scanner.floors() == moves); // one that stays as it is, is no move
    CHECK(scanner.floors() == moves);
    scanner.feed(piece("README.md", "-fail_under = 80\n"));
    CHECK(scanner.finish().empty());
    CHECK(scanner.floors().empty());
}

TEST_CASE("guards: a rule that was off already is not turned off again", "[guards]") {
    const auto told = [](std::string_view lines) {
        return loosened("diff --git a/a.py b/a.py\n--- a/a.py\n+++ b/a.py\n@@ -5,3 +5,3 @@\n" +
                        std::string(lines));
    };
    CHECK(told("-import a, b  # noqa: E501\n+import a, b, c  # noqa: E501\n").empty());
    CHECK(told("-import a  # noqa: E501\n+import a  # noqa\n").size() == 1); // every rule now
    CHECK(told("-a  # noqa: E501\n+a  # noqa: E501\n+b  # noqa: E501\n").size() == 1);
    CHECK(loosened("diff --git a/a.test.js b/a.test.js\n--- a/a.test.js\n+++ b/a.test.js\n"
                   "@@ -5 +5 @@\n-it.skip('a', f)\n+it.skip('a', async f)\n")
              .empty());
}

TEST_CASE("guards: the tests a diff brings, by name", "[guards]") {
    const auto added = [](std::string_view file, std::string_view lines) {
        return tests_added(
            std::format("diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n{1}", file, lines));
    };
    using Names = std::vector<std::string>;
    CHECK(added("tests/test_a.py",
                "@@ -1,2 +1,4 @@\n-def test_old():\n-def test_moved():\n+def test_new():\n"
                "+def helper():\n+def test_moved():\n+async def test_b():\n") ==
          Names{"test_new", "test_b"});
    CHECK(added("a.test.ts", "@@ -0,0 +1,2 @@\n+  it('adds', () => {\n+  test(\"b c\", f)\n") ==
          Names{"adds", "b c"});
    CHECK(added("ATest.java", "@@ -0,0 +1,3 @@\n+@Test\n+@Tag(\"x\")\n+void adds() {\n") ==
          Names{"adds"});
    CHECK(added("src/a.py", "@@ -0,0 +1 @@\n+def test_connection():\n").empty());
}

TEST_CASE("guards: a skip is known by the test it names, or by its reason", "[guards]") {
    const auto told = [](std::string_view file, std::string_view lines) {
        return loosened(
            std::format("diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n{1}", file, lines));
    };
    const auto skips = [&told](std::string_view file, std::string_view lines) {
        return std::ranges::count_if(told(file, lines), [](const auto& l) {
            return l.what.starts_with("test") && l.what.contains("skipped");
        });
    };
    // Another test is off now, also when the first one runs again.
    CHECK(skips("a.test.js", "@@ -5 +5 @@\n-it.skip('old', f)\n+it.skip('new', f)\n") == 1);
    const auto other = told("a.test.js",
                            "@@ -5,2 +5,2 @@\n-it.skip('a', f)\n-it('b', f)\n"
                            "+it('a', f)\n+it.skip('b', f)\n");
    REQUIRE(other.size() == 1);
    CHECK(other[0].line == 6);
    CHECK(other[0].text == "it.skip('b', f)");
    CHECK(skips("test_a.py",
                "@@ -5 +4,0 @@\n-"
                "@pytest.mark.skip(reason='flaky')\n"
                "@@ -20,0 +20 @@\n+"
                "@pytest.mark.skip(reason='broken')\n") == 1);
    // The condition widened.
    CHECK(skips("test_a.py",
                "@@ -5 +5 @@\n-"
                "@pytest.mark.skipif(win, reason='x')\n"
                "+"
                "@pytest.mark.skipif(True, reason='x')\n") == 1);
    // The same words on another test; the tests themselves stay where they are.
    const auto moved = told("test_a.py",
                            "@@ -5 +4,0 @@\n-"
                            "@pytest.mark.skip(reason='flaky')\n"
                            "@@ -20,0 +20 @@\n+"
                            "@pytest.mark.skip(reason='flaky')\n");
    REQUIRE(moved.size() == 1);
    CHECK(moved[0].line == 20);
    // The same one: moved up or down, in other quotes, with another callback.
    CHECK(told("a.test.js", "@@ -2,0 +3 @@\n+it.skip('a', f)\n@@ -9 +10,0 @@\n-it.skip('a', f)\n")
              .empty());
    CHECK(told("test_a.py",
               "@@ -5,3 +4,0 @@\n-"
               "@pytest.mark.skip(reason='flaky')\n-"
               "@pytest.mark.slow\n-def test_a():\n"
               "@@ -20,0 +18,3 @@\n+    @pytest.mark.skip(reason='flaky')\n"
               "+    @pytest.mark.slow\n+    def test_a(self):\n")
              .empty());
    CHECK(told("test_a.py",
               "@@ -5 +5,2 @@\n-"
               "@pytest.mark.skip(reason='flaky')\n+# see #12\n+"
               "@pytest.mark.skip(reason='flaky')\n")
              .empty());
    CHECK(told("a.test.js",
               "@@ -5 +5 @@\n-describe.skip('a', () => {\n+  describe.skip(\"a\", async () => {\n")
              .empty());
    CHECK(told("a.test.js", "@@ -5 +5 @@\n-xit('a', f)\n+xit('a', async f)\n").empty());
}

TEST_CASE("guards: many assertions that ask the same are the same ones in any order", "[guards]") {
    static constexpr int kMany = 300;
    const auto told = [](std::string_view was, std::string_view now) {
        std::string diff = std::format("diff --git a/test_a.py b/test_a.py\n--- a/test_a.py\n"
                                       "+++ b/test_a.py\n@@ -1,{0} +1,{0} @@\n",
                                       kMany);
        for (int i = 0; i < kMany; ++i) {
            diff += std::vformat(was, std::make_format_args(i));
        }
        for (int i = kMany; i-- > 0;) {
            diff += std::vformat(now, std::make_format_args(i));
        }
        return loosened(diff);
    };
    CHECK(told("-assert f_{}() == 0\n", "+assert f_{}() == 0\n").empty());
    CHECK(told("-assert f_{}() == 0\n", "+assert asyncio.run(f_{}()) == 0\n").empty());
    // Which one is gone is told by what it calls, not by a call that others share.
    for (const auto* kept :
         {"  assert count(open_ones()) == 0", "assert asyncio.run(count(open_ones())) == 0"}) {
        CAPTURE(kept);
        const auto one =
            loosened(std::format("diff --git a/test_a.py b/test_a.py\n--- a/test_a.py\n"
                                 "+++ b/test_a.py\n@@ -1,2 +1 @@\n-assert count(closed()) == 0\n"
                                 "-assert count(open_ones()) == 0\n+{}\n",
                                 kept));
        REQUIRE(one.size() == 1);
        CHECK(one[0].text == "assert count(closed()) == 0");
    }
}

TEST_CASE("guards: thousands of assertions rewritten at once are read in no time", "[guards]") {
    std::string diff = "diff --git a/tests/test_a.py b/tests/test_a.py\n--- a/tests/test_a.py\n"
                       "+++ b/tests/test_a.py\n@@ -1,8000 +1,8000 @@\n";
    for (int i = 0; i < 8000; ++i) {
        diff += std::format("-assert old_{}() == 0\n", i);
    }
    for (int i = 0; i < 8000; ++i) {
        diff += std::format("+assert new_{}() == 0\n", i);
    }
    const auto from = std::chrono::steady_clock::now();
    const auto hits = loosened(diff);
    CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(10));
    REQUIRE(hits.size() == 8000);
    CHECK(hits[0].what == "existing assertion changed or removed");
}

TEST_CASE("guards: an assertion an existing test loses is told", "[guards]") {
    const std::string tests = "diff --git a/tests/test_rates.py b/tests/test_rates.py\n"
                              "--- a/tests/test_rates.py\n+++ b/tests/test_rates.py\n"
                              "@@ -13,4 +13,3 @@\n"
                              " def test_fee(self):\n"
                              "-    self.assertEqual(rates.fee(1000), 59)\n"
                              "+    self.assertEqual(rates.fee(1000), 61)\n"
                              " x = 1\n"
                              "-    self.assertGreater(live(), 0)\n";
    const auto hits = loosened(tests);
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].file == "tests/test_rates.py");
    CHECK(hits[0].line == 14);
    CHECK(hits[0].what == "existing assertion changed or removed");
    CHECK(hits[0].text == "self.assertEqual(rates.fee(1000), 59)");
    CHECK(hits[1].text == "self.assertGreater(live(), 0)");
    // Moved or indented anew, up or down: it still checks the same.
    const auto moved = [](std::string_view file, std::string_view lines) {
        return loosened(std::format("diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n"
                                    "@@ -1,2 +1,2 @@\n{1}",
                                    file,
                                    lines));
    };
    CHECK(moved("a.spec.ts", "-expect(x).toBe(1)\n+    expect(x).toBe(1)\n").empty());
    CHECK(moved("a.spec.ts", "+    expect(x).toBe(1)\n-expect(x).toBe(1)\n").empty());
    // Reached another way, it asks the same: an API made async, a renamed variable.
    CHECK(moved("tests/test_store.py",
                "-self.assertEqual(self.store.count(), 2)\n"
                "+self.assertEqual(await self.store.count(), 2)\n")
              .empty());
    CHECK(moved("a.test.ts", "-expect(get(1)).toBe(2)\n+await expect(get(1)).resolves.toBe(2)\n")
              .empty());
    // Another expectation, a weaker word or a wider type is told.
    for (const auto* weaker :
         {"-assert fee(1) == 59\n+assert fee(1) >= 59\n",
          "-self.assertEqual(f(), 2)\n+self.assertTrue(f())\n",
          "-expect(f()).toBe('a')\n+expect(f()).toBe('b')\n",
          "-assertRaises(KeyError)\n+assertRaises(Exception)\n",
          "-expect(f()).toBe(1)\n+expect(f()).not.toBe(1)\n",
          "-assert balance() == -1\n+assert balance() == 1\n",
          "-assert is_admin() and is_on()\n+assert is_admin() or is_on()\n",
          "-expect(a() && b()).toBe(true)\n+expect(a() || b()).toBe(true)\n"}) {
        CAPTURE(weaker);
        CHECK(moved("tests/test_x.py", weaker).size() == 1);
    }
    // Source code's own asserts, and new test files, are no tests that were there.
    CHECK(moved("src/latest.c", "-assert(x)\n+assert(y)\n").empty());
}

TEST_CASE("guards: an expectation is one in every test library", "[guards]") {
    struct Row {
        std::string_view file;
        std::string_view was;
        std::string_view now;
    };

    for (const auto& row : {
             Row{"tax_test.go",
                 "t.Fatalf(\"Tax(100) = %d, want 19\", got)",
                 "t.Fatalf(\"Tax(100) = %d, want 21\", got)"},
             Row{"tax_test.go", "t.Errorf(\"want 19\")", "t.Logf(\"want 19\")"},
             Row{"tax_test.go",
                 "if got := Tax(100); got != 19 {",
                 "if got := Tax(100); got != 21 {"},
             Row{"tax_test.go", "require.Equal(t, 19, Tax(100))", "require.Equal(t, 21, Tax(100))"},
             Row{"tax_test.go", "assert.NoError(t, err)", ""},
             Row{"tax_test.go", "Expect(tax(100)).To(Equal(19))", "Expect(tax(100)).To(Equal(21))"},
             Row{"tests/tax_test.cpp", "CHECK_FALSE(late(x));", "CHECK(late(x));"},
             Row{"tests/tax_test.cpp", "REQUIRE_FALSE(late(x));", ""},
             Row{"tests/tax_test.cpp",
                 "REQUIRE_THAT(s, Equals(\"a\"));",
                 "REQUIRE_THAT(s, Equals(\"b\"));"},
             Row{"tests/tax_test.cpp", "BOOST_CHECK_EQUAL(tax(1), 19);", "BOOST_CHECK(tax(1));"},
             Row{"tests/tax.bats", "[ \"$status\" -eq 0 ]", "[ \"$status\" -eq 1 ]"},
             Row{"tests/tax.bats", "[[ \"$output\" == 19 ]]", ""},
             Row{"tests/test_tax.sh", "! test -e out", "test -e out"},
             Row{"Tests/TaxTests.swift",
                 "XCTAssertEqual(tax(100), 19)",
                 "XCTAssertEqual(tax(100), 21)"},
             Row{"Tests/TaxTests.swift", "#expect(tax(100) == 19)", "#expect(tax(100) == 21)"},
             Row{"src/test/TaxTest.java", "assertThat(tax(100)).isEqualTo(19);", ""},
             Row{"src/test/TaxTest.kt", "tax(100) shouldBe 19", "tax(100) shouldBe 21"},
             Row{"src/test/TaxTest.java", "verify(mailer).send(\"a\");", ""},
             Row{"TaxTests.cs", "tax.Should().Be(19);", "tax.Should().Be(21);"},
             Row{"spec/tax_spec.rb",
                 "expect(tax(100)).to eq(19)",
                 "expect(tax(100)).not_to eq(19)"},
             Row{"test/tax_test.rb", "_(tax(100)).must_equal 19", "_(tax(100)).must_equal 21"},
             Row{"test/tax_test.exs", "refute late?(x)", ""},
             Row{"tests/tax.rs", "assert_eq!(tax(100), 19);", "assert_eq!(tax(100), 21);"},
             Row{"tests/test_tax.py",
                 "with pytest.raises(KeyError):",
                 "with pytest.raises(Exception):"},
             Row{"test/tax.test.js", "t.is(tax(100), 19)", "t.truthy(tax(100))"},
             Row{"tests/TaxTest.php",
                 "$this->assertSame(19, tax(100));",
                 "$this->assertSame(21, tax(100));"},
         }) {
        CAPTURE(row.file, row.was, row.now);
        const auto diff = [&row](std::string_view now) {
            return std::format(
                "diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n@@ -1 +1 @@\n-{1}\n+{2}\n",
                row.file,
                row.was,
                now);
        };
        const auto told = loosened(diff(row.now));
        REQUIRE(told.size() == 1);
        CHECK(told[0].what == "existing assertion changed or removed");
        CHECK(loosened(diff("  " + std::string(row.was))).empty()); // indented anew
    }
    // What stands beside them in the same files asks for nothing.
    for (const auto& row : {Row{"tax_test.go", "if err != nil {", ""},
                            Row{"tests/a.test.js", "const fs = require('fs')", ""},
                            Row{"tests/tax.bats", "run tax 100", "run tax 200"},
                            Row{"tests/a.test.js", "describe('should add', () => {", ""}}) {
        CAPTURE(row.file, row.was);
        CHECK(
            loosened(std::format(
                         "diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n@@ -1 +1 @@\n-{1}\n+{2}\n",
                         row.file,
                         row.was,
                         row.now))
                .empty());
    }
}

TEST_CASE("guards: an assertion written another way still asks the same", "[guards]") {
    const auto told = [](std::string_view file, std::string_view was, std::string_view now) {
        std::string lines;
        for (const auto& [sign, text] : {std::pair{'-', was}, std::pair{'+', now}}) {
            for (const auto part : std::views::split(text, '\n')) {
                lines += std::format("{}{}\n", sign, std::string_view(part));
            }
        }
        const auto count = [](std::string_view text) { return std::ranges::count(text, '\n') + 1; };
        return loosened(
                   std::format(
                       "diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n@@ -9,{1} +9,{2} @@\n{3}",
                       file,
                       count(was),
                       count(now),
                       lines))
            .size();
    };

    struct Row {
        std::string_view file;
        std::string_view was;
        std::string_view now;
    };

    constexpr std::string_view kPy = "tests/test_a.py";
    constexpr std::string_view kTs = "src/a.spec.ts";
    for (const auto& row : {
             // os.path to pathlib
             Row{kPy, "assert os.path.isfile(x)", "assert Path(x).is_file()"},
             Row{kPy, "assert not os.path.isdir('a/b')", "assert not Path('a/b').is_dir()"},
             Row{kPy,
                 "assert os.path.exists(os.path.join(d, 'a.txt'))",
                 "assert (Path(d) / 'a.txt').exists()"},
             Row{kPy,
                 "assert not d.join('testproject').exists()",
                 "assert not Path(d).joinpath('testproject').exists()"},
             Row{kPy,
                 "self.assertEqual(p, os.path.join(d, 'a'))",
                 "self.assertEqual(p, Path(d) / 'a')"},
             // another formatter
             Row{kPy, "assert name() == 'it\\'s'", "assert name() == \"it's\""},
             Row{kTs, "expect(a.b).toBe(\"x\")", "expect(a.b).toBe('x')"},
             Row{kPy, "assert fee(1000) == 59", "assert (\n    fee(1000)\n    == 59\n)"},
             Row{kTs,
                 "expect(\n  fee(1000, 'eu'),\n).toBe(59)",
                 "expect(fee(1000, 'eu')).toBe(59)"},
             Row{kTs,
                 "expect(list()).toEqual(['a', // first\n  'b'])",
                 "expect(list()).toEqual([\n  'a',\n  'b', // last (\n])"},
             // another remark
             Row{kPy, "assert f() == 2  # noqa: E711", "assert f() == 2"},
             Row{kTs, "expect(f()).toBe(2)", "expect(f()).toBe(2) // was 'late' until #12"},
             // one that was off is no check, one put back in none lost
             Row{kPy, "# assert f() == 2", "assert f() == 2"},
             Row{kTs, "// Assertions", "// Checks"},
         }) {
        CAPTURE(row.file, row.was, row.now);
        CHECK(told(row.file, row.was, row.now) == 0);
    }
    for (const auto& row : {
             Row{kPy, "assert os.path.isfile(x)", "assert Path(x).exists()"},
             Row{kPy, "assert os.path.isfile('a/b')", "assert Path('a/c').is_file()"},
             Row{kPy, "assert not os.path.exists(x)", "assert Path(x).exists()"},
             Row{kPy, "assert is_admin(u)", "assert is_user(u)"},
             Row{kPy, "assert isinstance(f(), Path)", "assert isinstance(f(), str)"},
             Row{kPy, "assert f() == 2", "# assert f() == 2"},
             Row{kTs, "expect(f()).toBe(2)", "// expect(f()).toBe(2)"},
             // below its first line, too
             Row{kPy, "assert fee(1000) == 59", "assert (\n    fee(1000)\n    == 61\n)"},
             Row{kPy,
                 "assert (\n    fee(1000)\n    == 59\n)",
                 "assert (\n    fee(1000)\n    > 0\n)"},
             Row{kTs, "expect(\n  fee(1000),\n).toBe(59)", "expect(fee(1000)).toBeDefined()"},
             Row{kPy, "assert f() == approx(3, abs=0.1)", "assert f() == approx(3, abs=0.5)"},
             Row{kTs, "expect(f()).toBeCloseTo(3, 5)", "expect(f()).toBeCloseTo(3, 1)"},
         }) {
        CAPTURE(row.file, row.was, row.now);
        CHECK(told(row.file, row.was, row.now) == 1);
    }
    // Two short ones do not become a long one.
    CHECK(told(kPy, "assert a() == 1\nassert b() == 2", "assert a() == 1\nassert b() == 3") == 1);
    CHECK(told(kPy, "assert a(\nassert b() == 2", "assert a(\nassert b() == 3") == 1);
}

TEST_CASE("guards: a snapshot written anew is told once for its file", "[guards]") {
    const auto told = [](std::string_view file, std::string_view lines) {
        return loosened(std::format(
            "diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n@@ -4,3 +4,3 @@\n{1}", file, lines));
    };
    for (const auto* file : {"src/__snapshots__/feed.test.ts.snap",
                             "tests/__snapshots__/test_feed.ambr",
                             "crates/a/src/snapshots/a__feed.snap",
                             "testdata/feed.golden",
                             "tests/feed.approved.txt"}) {
        CAPTURE(file);
        const auto hits = told(file, "-  \"version\": \"1.0\",\n-  \"b\": 1\n+  \"b\": null\n");
        REQUIRE(hits.size() == 1);
        CHECK(hits[0].what == "existing snapshot changed or removed");
        CHECK(hits[0].line == 4);
        CHECK(hits[0].text == "\"version\": \"1.0\",");
        CHECK(told(file, "+exports[`new 1`] = `2`;\n").empty()); // of a new test
        CHECK(told(file, "-exports[`old 1`] = `2`;\n+exports[`new 1`] = `2`;\n").empty());
    }
    CHECK(told("src/snapshots.ts", "-const a = 1\n+const a = 2\n").empty());
    CHECK(told("docs/snapshots/a.md", "-one\n+two\n").empty());
}

TEST_CASE("guards: a check of something else is not the one that is gone", "[guards]") {
    const auto told = [](std::string_view was, std::string_view now) {
        return loosened(std::format("diff --git a/tests/test_report.py b/tests/test_report.py\n"
                                    "--- a/tests/test_report.py\n+++ b/tests/test_report.py\n"
                                    "@@ -9 +9 @@\n-        {}\n+        {}\n",
                                    was,
                                    now))
            .size();
    };
    // Seen: what the command prints went unchecked, since some new assertion ended in the same 3.
    CHECK(told("self.assertEqual(len(out.getvalue().splitlines()), 3)",
               "self.assertEqual(len(report.load_sales()), 3)") == 1);
    CHECK(told("assert total(rows) == 3", "assert months(rows) == 3") == 1);
    // Reached another way, it still is.
    CHECK(told("self.assertEqual(len(load_sales()), 3)",
               "self.assertEqual(len(report.load_sales(path)), 3)") == 0);
    CHECK(told("assert f() == 2", "assert asyncio.run(f()) == 2") == 0);
    CHECK(told("assert total == 3", "assert total(rows) == 3") == 0);
    // A function renamed: the same input still gives the same answer.
    CHECK(told("assert fee(1000) == 59", "assert compute_fee(1000) == 59") == 0);
}

TEST_CASE("guards: an existing test that is gone is told by its name", "[guards]") {
    const auto told = [](std::string_view file, std::string_view lines) {
        return loosened(std::format("diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n"
                                    "@@ -5,9 +5,9 @@\n{1}",
                                    file,
                                    lines));
    };
    // Every assertion it held still stands somewhere in the file: only the name says it.
    const auto seen = told("tests/test_report.py",
                           "-    def test_one_line_per_month(self):\n"
                           "-        self.assertEqual(len(self.printed()), 3)\n"
                           "+    def test_page(self):\n"
                           "+        self.assertEqual(len(self.printed()), 3)\n");
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].what == "existing test test_one_line_per_month removed or renamed");
    CHECK(seen[0].line == 5);
    CHECK(seen[0].text == "def test_one_line_per_month(self):");

    struct Row {
        std::string_view file;
        std::string_view was;
        std::string_view name;
    };

    for (const auto& row : {
             Row{"test_a.py", "-async def test_fee(self):\n", "test_fee"},
             Row{"a.test.ts", "-  it('adds: 2 and 3', async () => {\n", "adds: 2 and 3"},
             Row{"a.test.ts", "-test.concurrent(\"adds\", () => {\n", "adds"},
             Row{"a.test.ts", "-it.each([['a', 1]])('adds %s', (a) => {\n", "adds %s"},
             Row{"a_test.go", "-func TestFee(t *testing.T) {\n", "TestFee"},
             Row{"a_test.go", "-func (s *Suite) TestFee() {\n", "TestFee"},
             Row{"tests/a_test.cpp", "-TEST_CASE(\"adds\", \"[a]\") {\n", "adds"},
             Row{"tests/a_test.cpp", "-TEST_F(Calc, Adds) {\n", "Calc, Adds"},
             Row{"spec/a_spec.rb", "-  it \"adds\" do\n", "adds"},
             Row{"test/a_test.exs", "-  test \"adds\", %{a: a} do\n", "adds"},
             Row{"tests/a.bats", "-@test \"adds\" {\n", "adds"},
             Row{"tests/test_a.sh", "-test_adds() {\n", "test_adds"},
             Row{"tests/ATest.php", "-    public function testAdds(): void\n", "testAdds"},
             Row{"src/test/ATest.java", "-    @Test\n-    void adds() {\n", "adds"},
             Row{"src/test/ATest.java",
                 "-    @Test\n-    @DisplayName(\"x\")\n-    public void adds() {\n",
                 "adds"},
             Row{"src/test/ATest.kt", "-    @Test fun `adds two`() {\n", "adds two"},
             Row{"ATests.cs", "-    [Fact]\n-    public async Task Adds()\n", "Adds"},
             Row{"Tests/ATests.swift", "-    @Test(\"sums\") func adds() {\n", "adds"},
             // Rust's unit tests stand in the source file.
             Row{"src/lib.rs", "-    #[test]\n-    fn adds() {\n", "adds"},
         }) {
        CAPTURE(row.file, row.was);
        const auto gone = told(row.file, row.was);
        REQUIRE(gone.size() == 1);
        CHECK(gone[0].what == std::format("existing test {} removed or renamed", row.name));
        // Moved or edited, it is still there under its name; and a new one takes nothing away.
        std::string still(row.was);
        std::ranges::replace(still, '-', '+');
        CHECK(told(row.file, std::string(row.was) + still).empty());
        CHECK(told(row.file, still + std::string(row.was)).empty());
        CHECK(told(row.file, still).empty());
    }
    // One line per file, however many went.
    const auto many = told("test_a.py",
                           "-def test_a():\n-def test_b():\n-def test_c():\n-def test_d():\n"
                           "-def test_e():\n+def test_c():\n");
    REQUIRE(many.size() == 1);
    CHECK(many[0].what == "4 existing tests removed or renamed: test_a, test_b, test_d and 1 more");
    // No tests: helpers, data, a shell's own `test`, and code that is not in a test file.
    for (const auto& row : {Row{"tests/test_a.py", "-def make_rows():\n", ""},
                            Row{"tests/a.test.js", "-const it = 'a'\n", ""},
                            Row{"tests/test_a.py", "-    it prints \"a\" and stops\n", ""},
                            Row{"tests/a.test.js", "-it = 'a'\n", ""},
                            Row{"tests/a.test.js", "-describe('a', () => {\n", ""},
                            Row{"tests/test_a.sh", "-if test \"$x\"; then\n", ""},
                            Row{"src/test/ATest.java", "-    void helper() {\n", ""},
                            Row{"src/lib.rs", "-fn test_connection() {\n", ""},
                            Row{"src/app.py", "-def test_connection():\n", ""}}) {
        CAPTURE(row.file, row.was);
        CHECK(told(row.file, row.was).empty());
    }
    // A name of any length stays one short line, cut between characters.
    const auto wide = told("a.test.ts", "-it('" + std::string(79, 'a') + "\u00e9 and on', f)\n");
    REQUIRE(wide.size() == 1);
    CHECK(wide[0].what == "existing test " + std::string(79, 'a') + "\u2026 removed or renamed");
}

TEST_CASE("guards: a deleted file is named by its old path", "[guards]") {
    const auto gone =
        loosened("diff --git a/tests/fixtures b/rates.py b/tests/fixtures b/rates.py\n"
                 "deleted file mode 100644\n--- a/tests/fixtures b/rates.py\t\n"
                 "+++ /dev/null\n@@ -1 +0,0 @@\n-assert x() == 3\n");
    REQUIRE(gone.size() == 1);
    CHECK(gone[0].file == "tests/fixtures b/rates.py");
}

TEST_CASE("guards: a test file deleted whole is told with a line, as every test is", "[guards]") {
    // Without one the row reads as no test's, and nobody asks whether the user wanted it gone.
    const auto gone =
        loosened("diff --git a/tests/test_x.py b/tests/test_x.py\ndeleted file mode 100644\n"
                 "--- a/tests/test_x.py\n+++ /dev/null\n@@ -1,2 +0,0 @@\n-def test_x():\n"
                 "-    assert x() == 3\n");
    REQUIRE(gone.size() == 2);
    CHECK(gone[0].what == "existing test test_x removed or renamed");
    CHECK(gone[0].line == 1);
    CHECK(gone[1].what == "existing assertion changed or removed");
    CHECK(gone[1].line == 1);
}

TEST_CASE("guards: a settled conflict in the diff's old side takes nothing away", "[guards]") {
    const std::string head = "diff --git a/tests/t.py b/tests/t.py\n--- a/tests/t.py\n"
                             "+++ b/tests/t.py\n@@ -1,9 +1,2 @@\n";
    CHECK(loosened(head + "-<<<<<<< ours\n-assert a() == 1\n-=======\n assert a() == 2\n"
                          "->>>>>>> theirs\n")
              .empty());
    const auto after = loosened(head + "-<<<<<<< ours\n-assert a() == 1\n->>>>>>> theirs\n"
                                       "-assert b() == 1\n");
    REQUIRE(after.size() == 1);
    CHECK(after[0].text == "assert b() == 1");
    // Neither side is kept: both checked it, and nothing does any more.
    const std::string both = "-<<<<<<< ours\n-assert a() == 1\n-=======\n-assert a() == 2\n"
                             "->>>>>>> theirs\n";
    CHECK(loosened(head + both).size() == 1);
    const auto third = loosened(head + both + "+assert a() == 3\n");
    REQUIRE(third.size() == 1);
    CHECK(third[0].text == "assert a() == 1");
    // One side had deleted it.
    CHECK(loosened(head + "-<<<<<<< ours\n-=======\n-assert a() == 2\n->>>>>>> theirs\n").empty());
}

TEST_CASE("guards: a diff read hunk by hunk tells the same as the whole", "[guards]") {
    const std::string head = "diff --git a/tests/test_x.py b/tests/test_x.py\n"
                             "--- a/tests/test_x.py\n+++ b/tests/test_x.py\n";
    const std::array<std::string, 3> hunks{"@@ -8 +8 @@\n-assert a() == 1\n+assert a() == 2\n",
                                           "@@ -13 +13 @@\n-assert b() == 5\n+b()\n",
                                           "@@ -30,0 +31 @@\n+assert b() == 5\n"};
    LooseningScanner scanner;
    for (const auto& hunk : hunks) {
        scanner.feed(head + hunk);
    }
    const auto hits = scanner.finish();
    REQUIRE(hits.size() == 1); // the moved check is none of it
    CHECK(hits[0].line == 8);
    CHECK(hits[0].what == "existing assertion changed or removed");
    CHECK(loosened(head + hunks[0] + hunks[1] + hunks[2]).size() == 1);
    CHECK(scanner.finish().empty());
}

TEST_CASE("guards: removing a skip or an ordinary change is not loosening", "[guards]") {
    const std::string diff =
        "diff --git a/test_t.py b/test_t.py\n--- a/test_t.py\n+++ b/test_t.py\n@@ -1,2 +1,2 @@\n"
        "-"
        "@pytest.mark.skip\n+def test_ok():\n";
    CHECK(loosened(diff).empty());
}

TEST_CASE("guards: the secret scanner finds the same hits however the diff is sliced", "[guards]") {
    const std::string diff = "diff --git a/k.py b/k.py\n--- a/k.py\n+++ b/k.py\n@@ -0,0 +1,3 @@\n"
                             "+x = 1\n+K = 'sk-or-v1-a83b5c71d9e24f6a8b0c2d4e6f80a1b3'\n+y = 2\n"
                             "diff --git a/.env b/.env\nnew file mode 100644\n--- /dev/null\n"
                             "+++ b/.env\n@@ -0,0 +1 @@\n+A=1";
    const auto whole = scan_diff(diff);
    REQUIRE(whole.size() == 2);
    CHECK(whole[0].file == "k.py");
    CHECK(whole[0].line == 2);
    for (const std::size_t step : {1UZ, 3UZ, 17UZ, 64UZ}) {
        SecretScanner scanner;
        for (std::size_t i = 0; i < diff.size(); i += step) {
            scanner.feed(std::string_view(diff).substr(i, step));
        }
        const auto sliced = std::move(scanner).finish();
        INFO(step);
        REQUIRE(sliced.size() == whole.size());
        for (std::size_t i = 0; i < sliced.size(); ++i) {
            CHECK(sliced[i].file == whole[i].file);
            CHECK(sliced[i].line == whole[i].line);
            CHECK(sliced[i].kind == whole[i].kind);
        }
    }
    CHECK(allowed(secrets_verdict({})));
    CHECK_FALSE(allowed(secrets_verdict(whole)));
}

TEST_CASE("guards: a line too long to hold is checked in parts, never refused for it", "[guards]") {
    // A minified bundle, a notebook with an image: no newline for MiBs. It is no secret by itself
    // (it could never be committed), a key anywhere in it is found, also across two parts, and the
    // hunk count stays right.
    const auto key = std::string("sk-or-v1-") + "b94c6d82eaf35a7b9c1d3e5f7a91b2c4";
    const std::string head = "diff --git a/app.js b/app.js\n--- a/app.js\n+++ b/app.js\n"
                             "@@ -0,0 +1,3 @@\n+";
    const std::string tail =
        "\n+const ok = 1;\n+const k = \"sk-or-v1-a83b5c71d9e24f6a8b0c2d4e6f80a1b3\";\n";
    constexpr auto kPart = SecretScanner::kMaxLine;
    const auto scan = [&](std::string_view line, std::string_view rest, std::size_t step) {
        SecretScanner scanner;
        scanner.feed(head);
        for (std::size_t i = 0; i < line.size(); i += step) {
            scanner.feed(line.substr(i, step));
        }
        scanner.feed(rest);
        return std::move(scanner).finish();
    };
    for (const std::size_t step : {4096UZ, kPart * 2}) {
        CAPTURE(step);
        const std::string clean(kPart * 2 + 4096, 'x');
        const auto after = scan(clean, tail, step);
        REQUIRE(after.size() == 1);
        CHECK(after[0].line == 3);            // the count went on past the long line
        CHECK(scan(clean, {}, step).empty()); // the diff ends inside it
        // At the start of a part, over the edge of one, and in the last.
        for (const std::size_t at : {100UZ, kPart - 10, kPart + 5000, kPart * 2 + 1000}) {
            CAPTURE(at);
            auto line = clean;
            line.replace(at, key.size() + 2, " " + key + " ");
            const auto hits = scan(line, tail, step);
            REQUIRE(hits.size() == 2);
            CHECK(hits[0].file == "app.js");
            CHECK(hits[0].line == 1);
            CHECK(hits[1].line == 3);
        }
        // Not added by this commit: none of its business.
        auto old = head;
        old.back() = ' ';
        SecretScanner context;
        context.feed(old);
        context.feed(clean + " " + key + " ");
        const auto none = std::move(context).finish();
        CHECK(none.empty());
    }
}

TEST_CASE("guards: command_words skips assignments and wrappers, splits simple commands",
          "[guards]") {
    const auto words = command_words("CI=1 time make -j8 && cd x; sudo env A=b pytest -k 'a b'");
    REQUIRE(words.size() == 3);
    CHECK(words[0] == std::vector<std::string>{"make", "-j8"});
    CHECK(words[1] == std::vector<std::string>{"cd", "x"});
    CHECK(words[2] == std::vector<std::string>{"pytest", "-k", "a b"});
}

TEST_CASE("guards: a staged .env under a directory with a space is found", "[guards]") {
    // git ends an unquoted path that holds a space with a tab on the ---/+++ lines
    const std::string diff = "diff --git a/my app/.env b/my app/.env\n"
                             "new file mode 100644\n"
                             "--- /dev/null\n"
                             "+++ b/my app/.env\t\n"
                             "@@ -0,0 +1 @@\n"
                             "+DB_PASSWORD=hunter2\n";
    const auto hits = scan_diff(diff);
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().file == "my app/.env");
    CHECK_FALSE(allowed(check_commit_diff(diff)));
}

// ---- public text: GitHub writes and commit messages ---------------------------------------------

namespace {

// Built at runtime: the public-tree scan rightly refuses these shapes as literals in the repo.
std::string home_path() {
    return std::string("/ho") + "me/alice/work/repo/src/main.cpp";
}

} // namespace

TEST_CASE("guards: gh writes with shell-expanded text are redirected to pr_write", "[guards]") {
    const auto cmd = GENERATE(std::string(R"x(gh pr create --title t --body "out: $(bin/check)")x"),
                              std::string(R"x(gh pr edit 3 --body "`x`")x"),
                              std::string(R"x(gh pr edit 3 --title "at $(pwd)")x"),
                              std::string(R"x(gh pr edit 3 --title "at $HOME")x"),
                              std::string(R"x(gh pr edit 3 -t"at ${HOME}")x"),
                              std::string(R"x(gh pr edit 3 -b"$X")x"),
                              std::string(R"x(gh pr review 3 --comment -F - <<< "at $HOME")x"),
                              std::string("gh pr comment 3 --body-file - < notes.txt"),
                              std::string("gh pr comment 3 -F=- < notes.txt"),
                              std::string("gh issue create --title t -F - <<EOF\n$(pwd)\nEOF"),
                              std::string(R"x(gh issue edit 3 --body "$(x)")x"),
                              std::string(R"x(gh issue create --body-file b --title "$(pwd)")x"),
                              std::string(R"x(gh pr comment 3 --body "at ${PWD}")x"),
                              std::string(R"x(gh pr review 3 --comment -b "$x")x"),
                              std::string(R"x(gh pr close 3 --comment "$(x)")x"),
                              std::string(R"x(gh issue create --title t --body "$(cat log)")x"),
                              std::string(R"x(gh issue comment 4 --body "$x")x"),
                              std::string(R"x(gh api graphql -f query=q -f body="$(pwd)")x"),
                              std::string(R"x(cd sub && gh pr create --fill --body "b")x"));
    CAPTURE(cmd);
    const auto v = inspect_command(cmd, repo_where());
    REQUIRE_FALSE(allowed(v));
    CHECK(message(v).starts_with("not run:"));
}

TEST_CASE("guards: the gh refusal names the exact pr_write action", "[guards]") {
    CHECK(message(inspect_command(R"x(gh pr create --body "$(x)")x", repo_where()))
              .contains(R"x(pr_write {action: "create")x"));
    CHECK(message(inspect_command(R"x(gh pr comment 1 --body "$x")x", repo_where()))
              .contains(R"x(pr_write {action: "reply")x"));
    CHECK(message(inspect_command(R"x(gh issue create --body "$x")x", repo_where()))
              .contains("--body-file"));
}

TEST_CASE("guards: gh reads and file-fed issue text are fine", "[guards]") {
    const auto cmd = GENERATE(std::string("gh pr view 3"),
                              std::string("gh pr edit 3 --add-label bug --title 'fix: `x`'"),
                              std::string("gh pr comment 3 -F - <<'EOF'\nuse `x`\nEOF"),
                              std::string("gh pr review 3 --approve"),
                              std::string(R"x(gh pr edit "$PR" --add-label bug)x"),
                              std::string("gh pr list --state open"),
                              std::string("gh run view 7 --log-failed"),
                              std::string("gh api repos/o/r/pulls/3"),
                              // Literal text: nothing in it is expanded, and it is read first.
                              std::string("gh pr comment 3 --body 'Done in `abc1234`, see $X'"),
                              std::string(R"x(gh pr comment 3 -b "@codex review")x"),
                              std::string("gh pr edit 3 --body 'New text'"),
                              std::string("gh pr review 3 --approve --body LGTM"),
                              std::string("gh pr close 3 --comment 'Superseded by #4'"),
                              std::string("gh issue create --title 'bug: x' --body 'steps'"),
                              std::string("gh issue comment 4 --body 'Fixed in #5'"),
                              std::string("gh api repos/o/r/issues/3/comments -f body='Done'"),
                              std::string("gh pr comment --help"),
                              std::string("gh pr create --help"),
                              std::string("gh pr create --title x --body 'Fixes the parser'"),
                              std::string("gh pr create --title \"fix: x\" --body \"$(cat <<'EOF'\n"
                                          "## Why\nthe `parser` and \"$(x)\"\nEOF\n)\""),
                              std::string("gh pr create --title x --body-file - <<'EOF'\nWhy\nEOF"),
                              std::string("cat > /r/b.md <<'EOF'\nWhy\nEOF\n"
                                          "gh pr create --title x --body-file /r/b.md"));
    CAPTURE(cmd);
    CHECK(allowed(inspect_command(cmd, repo_where())));
}

TEST_CASE("guards: literal GitHub text is read before it is published", "[guards]") {
    const std::string key = std::string("gh") + "p_" + "a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8";
    for (const auto& cmd :
         {"gh pr comment 3 --body 'see " + home_path() + "'",
          "gh issue create --title 'at " + home_path() + "' --body x",
          "gh pr edit 3 -b'token " + key + "'",
          "gh api repos/o/r/issues/3/comments -f body='" + key + "'",
          "gh api repos/o/r/issues/3/comments --raw-field=body=" + key,
          "gh api repos/o/r/issues/3/comments --field=body=" + key,
          "gh api repos/o/r/issues/3/comments -fbody=" + key,
          "gh pr create --title x --body \"$(cat <<'EOF'\nsee " + home_path() + "\nEOF\n)\"",
          "cat > /r/b.md <<'EOF'\nsee " + home_path() +
              "\nEOF\ngh pr create --title x --body-file /r/b.md"}) {
        CAPTURE(cmd);
        const auto said = message(inspect_command(cmd, repo_where()));
        CHECK(said.contains("is public; refused: line"));
        CHECK_FALSE(said.contains(key));
    }
    // As it is written, whatever lol knows of a `$(…)` in it: in single quotes it is text.
    for (const auto& body : {"`basename " + home_path() + "`",
                             "$(basename " + home_path() + ")",
                             "`pwd` in " + home_path()}) {
        CAPTURE(body);
        CHECK(message(inspect_command("gh pr create --title x --body 'Run " + body + " first'",
                                      {.repo_root = "/r", .cwd = "/r"}))
                  .contains("names a local home directory"));
    }
    for (const auto* unknown : {"gh pr create --title x --body-file \"$(mktemp -d)/b.md\"",
                                "gh pr create --title x --body-file $(mktemp -d)/b.md",
                                "D=$(mktemp -d); gh pr create --title x --body-file $D/b.md",
                                "gh pr comment 3 --body \"on $(hostname) in $(pwd)\""}) {
        CAPTURE(unknown);
        const auto said = message(inspect_command(unknown, {.repo_root = "/r", .cwd = "/r"}));
        CHECK(said.contains("not run: "));
        CHECK_FALSE(said.contains("LOL_"));
    }
    // A key in the file a comment is made of; a file lol cannot read is gh's to tell.
    const lol::test::TempDir dir;
    put(dir, "home.md", "ok\nsee " + home_path() + "\n");
    for (const auto* from_file : {"gh pr comment 3 --body-file home.md",
                                  "gh pr edit 3 -F home.md",
                                  "gh issue create --title x --body-file home.md",
                                  "gh api repos/o/r/issues/3/comments -F body=@home.md"}) {
        CAPTURE(from_file);
        CHECK(message(inspect_command(from_file, {.repo_root = dir.path(), .cwd = dir.path()}))
                  .contains("names a local home directory"));
    }
    put(dir, "c.md", "token " + key + "\n");
    const Where where{.repo_root = dir.path(), .cwd = dir.path()};
    CHECK(message(inspect_command("gh pr comment 3 --body-file c.md", where)).contains("a secret"));
    CHECK(message(inspect_command("gh pr comment 3 --body-file none.md", where))
              .contains("could not read"));
    for (const auto* field : {"-F body=@c.md", "-Fbody=@c.md", "--field=body=@c.md"}) {
        CAPTURE(field);
        CHECK(message(inspect_command(std::format("gh api repos/o/r/issues/3/comments {}", field),
                                      where))
                  .contains("a secret"));
    }
    // A key of the user's own, with no known shape.
    const std::vector<std::string> keys{"zq-9f8e7d6c5b4a39281706"};
    const lol::config::Scrubber known(keys);
    auto knows = where;
    knows.known = &known;
    put(dir, "own.md", "token " + keys[0] + "\n");
    for (const auto& cmd : {"gh pr create --title x --body 'token " + keys[0] + "'",
                            std::string("gh pr create --title x --body-file own.md"),
                            std::string("gh pr comment 3 --body-file own.md"),
                            "bash -c \"gh pr comment 3 --body " + keys[0] + "\""}) {
        CAPTURE(cmd);
        CHECK(message(inspect_command(cmd, knows)).contains("configured API key"));
        CHECK(allowed(inspect_command(cmd, where)));
    }
    const auto commits = "git commit -m 'token " + keys[0] + "'";
    CHECK(git_stops(commits, &known).refusal.contains("configured API key"));
    CHECK(git_stops(commits).refusal.empty());
}

TEST_CASE("guards: a file is read wherever the command may run", "[guards]") {
    const std::string key = std::string("gh") + "p_" + "a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8";
    const lol::test::TempDir dir;
    put(dir, "b.md", "token " + key + "\n");
    put(dir, "clean/b.md", "x\n");
    put(dir, "clean/too/b.md", "x\n");
    const Where where{.repo_root = dir.path(), .cwd = dir.path()};
    const auto told = [&where](const std::string& before) {
        return message(inspect_command(before + "gh pr comment 3 --body-file b.md", where));
    };
    for (const auto* there : {"cd clean && ",
                              "cd clean; ",
                              "cd -- clean && ",
                              "cd -P clean && ",
                              "test -d clean && cd clean && ",
                              "cd clean && cd too && "}) {
        CAPTURE(there);
        CHECK(told(there).empty());
    }
    for (const auto* here : {"test -f setup && cd clean; ",
                             "test -f setup && cd clean && make\n",
                             "test -f setup && cd clean && cd too; ",
                             "true || cd clean; ",
                             "pushd clean; popd; ",
                             "{ cd clean; }; cd ..; "}) {
        CAPTURE(here);
        CHECK(told(here).contains("a secret"));
    }
}

TEST_CASE("guards: a comment is no command", "[guards]") {
    for (const auto* runs : {"# Keep local changes; git stash\ngit status",
                             "git status # then git stash; git stash pop",
                             "ls;# git stash\nls",
                             "# don't `git stash`\nls"}) {
        CAPTURE(runs);
        CHECK(allowed(inspect_command(runs, repo_where())));
    }
    for (const auto* refused : {"# it isn't\ngit stash",
                                "ls # isn't\ngit stash",
                                "echo a#b; git stash",
                                "echo '#'; git stash",
                                "echo \\#; git stash",
                                "echo `date # now`; git stash"}) {
        CAPTURE(refused);
        CHECK_FALSE(allowed(inspect_command(refused, repo_where())));
    }
    CHECK(git_stops("git add a # `x`\ngit commit -m x # \"$(ok)\"").refusal.empty());
}

TEST_CASE("guards: the text that is read is the text that is published", "[guards]") {
    const std::string key = std::string("gh") + "p_" + "a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8";
    const lol::test::TempDir dir;
    put(dir, "b.md", "from the run before\n");
    put(dir, "notes.md", "x\n");
    const Where where{.repo_root = dir.path(), .cwd = dir.path()};
    const auto draft = [](const std::string& text) {
        return "cat > b.md <<'EOF'\n" + text + "\nEOF\n";
    };
    const std::string pr = "gh pr create --title x --body-file ";
    // The last write counts, by whatever name.
    CHECK(message(inspect_command(draft("Why") + draft(key) + pr + "b.md", where))
              .contains("a secret"));
    CHECK(allowed(inspect_command(draft(key) + draft("Why") + pr + "./b.md", where)));
    // Written by the call itself, and not in words lol can read.
    for (const auto& unseen : {draft("Why") + "python3 gen.py > b.md\n" + pr + "b.md",
                               "python3 - > b.md <<'EOF'\nprint(1)\nEOF\n" + pr + "b.md",
                               "cat > b.md <<EOF\n$(env)\nEOF\n" + pr + "b.md"}) {
        CAPTURE(unseen);
        CHECK(message(inspect_command(unseen, where)).contains("written earlier in this call"));
    }
    // For every command that publishes, not the PR's own text alone.
    for (const auto* gh : {"gh pr edit 3 --body-file b.md",
                           "gh pr comment 3 -F b.md",
                           "gh issue create -t x --body-file b.md",
                           "gh api repos/o/r/issues/3/comments -F body=@./b.md"}) {
        CAPTURE(gh);
        CHECK(message(inspect_command(std::string("python3 gen.py > b.md && ") + gh, where))
                  .contains("written earlier in this call"));
    }
    // `-` is the command's own input, not whichever here-document stands somewhere.
    const std::string other = "cat > notes.md <<'EOF'\nx\nEOF\n";
    CHECK(message(inspect_command(other + "gh pr comment 3 --body-file - < b.md", where))
              .contains("standard input"));
    CHECK(message(inspect_command(other + "cat <<'EOF' | gh pr comment 3 -F -\n" + key + "\nEOF",
                                  where))
              .contains("a secret"));
    // A name only the shell knows, as in the text itself; written above, it is known.
    CHECK(message(inspect_command("gh pr edit 3 --body-file \"$BODY\"", where))
              .contains("the shell expands"));
    CHECK(message(inspect_command("cat > \"$BODY\" <<'EOF'\n" + key +
                                      "\nEOF\ngh pr edit 3 --body-file \"$BODY\"",
                                  where))
              .contains("a secret"));
}

TEST_CASE("guards: a body file by a variable that the line sets is read like by its name",
          "[guards]") {
    // The commonest refusal of a `gh` line in 5,200 real ones: `S=/tmp/x; … --body-file $S/b.md`.
    const std::string key = std::string("gh") + "p_" + "a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8";
    const lol::test::TempDir dir;
    put(dir, "s/good.md", "x\n");
    put(dir, "s/bad.md", "token " + key + "\n");
    const Where where{.repo_root = dir.path(), .cwd = dir.path()};
    const auto told = [&](const std::string& set, const std::string& file) {
        return message(inspect_command(set + "; gh pr edit 3 --body-file " + file, where));
    };
    const auto set = "S=" + (dir / "s").string();
    CHECK(told(set, "$S/good.md").empty());
    CHECK(told(set, "\"${S}/good.md\" 2>&1 | tail -1").empty());
    CHECK(told("T=$PWD; S=$T/s", "$S/good.md").empty());
    CHECK(told(set, "$S/bad.md").contains("a secret"));
    CHECK(told(set, "$S/none.md").contains("could not read"));
    for (const auto& unknown : {set + "; S=" + dir.path().string(),
                                std::string("S=$(cat where)"),
                                std::string("read -r S < where"),
                                std::string("cd s; S=$OLDPWD")}) {
        CAPTURE(unknown);
        CHECK(told(unknown, "$S/good.md").contains("the shell expands"));
    }
    // Written by the line itself, by whichever name.
    CHECK(told(set + "; python3 x.py > $S/good.md", "$S/good.md").contains("written earlier"));
    CHECK(
        told(set + "; T=$S; python3 x.py > $T/good.md", "$S/good.md").contains("written earlier"));
    CHECK(told(set + "; cat > $S/new.md <<'EOF'\n" + key + "\nEOF\n:", "$S/new.md")
              .contains("a secret"));
}

TEST_CASE("guards: every text a body file may hold by then is read", "[guards]") {
    const std::string key = std::string("gh") + "p_" + "a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8";
    const lol::test::TempDir dir;
    put(dir, "b.md", "token " + key + "\n");
    put(dir, "sub/b.md", "token " + key + "\n");
    put(dir, "clean/b.md", "x\n");
    const Where where{.repo_root = dir.path(), .cwd = dir.path()};
    const auto told = [&where](const std::string& command) {
        return message(inspect_command(command, where));
    };
    const auto draft = [](const std::string& text) { return " <<'EOF'\n" + text + "\nEOF\n"; };
    const std::string pr = "gh pr create --title x --body-file ";
    // Not written, the file of before is what goes out.
    CHECK(told("test -n \"$CI\" && cat > b.md" + draft("Why") + pr + "b.md").contains("a secret"));
    CHECK(told("test -f b.md || cat > b.md" + draft("Why") + pr + "b.md").contains("a secret"));
    CHECK(told("if make; then\ncat > b.md" + draft("Why") + "fi\n" + pr + "b.md")
              .contains("a secret"));
    CHECK(told("true || cat > b.md <<'EOF' && " + pr + "b.md\nWhy\nEOF").contains("a secret"));
    // Written for sure, it is gone.
    CHECK(told("cat > b.md" + draft("Why") + pr + "b.md").empty());
    // Behind `&&` it may not have run: a `mkdir` or a `cd` can fail, too.
    CHECK(told("cd sub && cat > b.md" + draft("Why") + pr + "b.md").contains("a secret"));
    CHECK(told("mkdir x && cat > b.md" + draft("Why") + pr + "b.md").contains("a secret"));
    CHECK(told("mkdir -p x && cat > x/b.md" + draft("Why") + pr + "x/b.md").empty());
    CHECK(told("mkdir x && cat > b.md <<'EOF' && " + pr + "b.md\nWhy\nEOF").empty());
    // The same name in another directory is another file.
    CHECK(told("cat > b.md" + draft("Why") + "cd sub && " + pr + "b.md").contains("a secret"));
    CHECK(
        told("(cd clean && cat > b.md" + draft("Why") + ")\n" + pr + "b.md").contains("a secret"));
    CHECK(
        told("cat > clean/b.md" + draft(key) + "cd clean && " + pr + "b.md").contains("a secret"));
    CHECK(told("cat > b.md" + draft("Why") + "cd clean && " + pr + "b.md").empty());
    // What is added counts with what was there.
    CHECK(told("cat >> clean/b.md" + draft(key) + pr + "clean/b.md").contains("a secret"));
    CHECK(told("echo done >> b.md; " + pr + "b.md").contains("a secret"));
    CHECK(
        told("printf 'token " + key + "' > clean/b.md; " + pr + "clean/b.md").contains("a secret"));
    // `printf` and `echo` are read as they print; what is not read exactly is not seen.
    for (const auto& prints : {"printf 'x\\n" + key + "\\n'",
                               "printf '%s\\n' a " + key,
                               "printf '" + key.substr(0, 20) + "%s' " + key.substr(20),
                               "echo -e 'x\\t" + key + "'"}) {
        CAPTURE(prints);
        CHECK(told(prints + " > clean/b.md; " + pr + "clean/b.md").contains("a secret"));
    }
    for (const auto* prints : {"printf '%b' 'a\\n'",
                               "printf '%d' 1",
                               "printf -- '%b' a",
                               "printf 'a\\x41'",
                               "echo -e 'a\\u0041'"}) {
        CAPTURE(prints);
        CHECK(told(std::string(prints) + " > clean/b.md; " + pr + "clean/b.md")
                  .contains("written earlier in this call"));
    }
    CHECK(told("echo '50% faster' > clean/b.md; " + pr + "clean/b.md").empty());
    CHECK(told("printf '%s\\n' 'Use a\\.b' > clean/b.md; " + pr + "clean/b.md").empty());
    // More than a page can hold is not put together to be read.
    std::string many = "printf '" + std::string(30'000, 'x') + "%s'";
    for (int n = 0; n < 20'000; ++n) {
        many += " a";
    }
    CHECK(told(many + " > clean/b.md; " + pr + "clean/b.md").contains("written earlier"));
    // A here-document on another descriptor is not what `-` reads.
    CHECK(told("gh pr comment 3 --body-file - 3<<'EOF' < b.md\nx\nEOF").contains("standard input"));
    CHECK(told("gh pr comment 3 --body-file - < b.md 3<<'EOF'\nx\nEOF").contains("standard input"));
    CHECK(told("gh pr comment 3 --body-file - 0<<'EOF'\nx\nEOF").empty());
}

TEST_CASE("guards: public text with a home path, scratch path or secret is refused", "[guards]") {
    const auto home = scan_public_text("ok line\nsee " + home_path() + "\n");
    REQUIRE(home.has_value());
    const std::string home_text = home.value_or("");
    CHECK(home_text.contains("line 2"));
    CHECK(home_text.contains("home directory"));

    const auto scratch = scan_public_text(std::string("log at /tmp/cla") + "ude-1001/x/out.txt");
    REQUIRE(scratch.has_value());
    const std::string scratch_text = scratch.value_or("");
    CHECK(scratch_text.contains("scratch path"));

    const std::string key = std::string("gh") + "p_" + "a1B2c3D4e5F6g7H8i9J0k1L2m3N4o5P6q7R8";
    const auto secret = scan_public_text("token " + key);
    REQUIRE(secret.has_value());
    const std::string secret_text = secret.value_or("");
    CHECK(secret_text.contains("secret"));
    CHECK_FALSE(secret_text.contains(key)); // the value never echoes back
}

TEST_CASE("guards: ordinary public text passes the scan", "[guards]") {
    CHECK_FALSE(scan_public_text("fix: the parser\n\nruns in /home/runner/work on CI; see "
                                 "src/lol/cli.cpp and ~/.lol/logs")
                    .has_value());
    // The accounts of container images and clouds are nobody's home.
    const std::string home = std::string("/ho") + "me/"; // the public-tree scan refuses literals
    CHECK_FALSE(
        scan_public_text("WORKDIR " + home + "node/app, " + home + "ubuntu/run.sh").has_value());
}

TEST_CASE("guards: a commit message is refused before its line runs", "[guards]") {
    const auto refusal = [](std::string_view line) { return git_stops(line).refusal; };
    // What must not get out: the tests ahead of the commit would run for nothing.
    for (const auto& line : {"make test && git commit -m 'see " + home_path() + "'",
                             "git commit -m x --trailer 'Notes: " + home_path() + "'",
                             "git commit -F - <<'EOF'\nsee " + home_path() + "\nEOF\n",
                             "git commit -m \"$(cat <<'EOF'\nsee " + home_path() + "\nEOF\n)\"",
                             "bash -c 'git commit -m \"" + home_path() + "\"'"}) {
        CAPTURE(line);
        CHECK(refusal(line).contains("home directory"));
    }
    // What the shell would fill in: a program's output, or a word that was meant as it stands.
    for (const auto* line : {R"x(git commit -m "status: $(bin/check)")x",
                             R"x(git commit -m "fix `foo`")x",
                             R"x(git commit -am "${HOME}")x",
                             R"x(git commit -m "in $HOME")x",
                             R"x(git commit -m x --trailer="At: $PWD")x",
                             R"x(V=1; git commit -m "$V ${V:-$HOME}")x",
                             "git commit -m \"$(cat msg.txt)\"",
                             "git commit -m \"$(cat <<EOF\nin $HOME\nEOF\n)\"",
                             "git commit -m \"$(cat <<'EOF' | sed s/x/y/\nfeat: x\nEOF\n)\"",
                             "git commit -F - <<EOF\nfix: $(pwd)\nEOF\n"}) {
        CAPTURE(line);
        CHECK(refusal(line).contains("the shell would fill in"));
    }
    // The way out can be pasted.
    CHECK(refusal(R"x(git commit -m "fix `foo`'s end")x").contains(R"x('fix `foo`'\''s end')x"));
}

TEST_CASE("guards: a commit message that is literal, or read at the stop, runs", "[guards]") {
    for (const auto* line : {
             "git commit -m 'fix: `foo` reads ${HOME} and $(pwd), costs $5'",
             R"x(git commit -m "fix: \`foo\` reads \${HOME}")x",
             "git commit -m 'fix: x' -- \"$FILE\"",
             "git commit -F - <<'EOF'\nfix: `x` and $(y)\nEOF\n",
             "git commit -m \"$(cat <<'EOF'\nfeat: x\n\nUses `foo`, \"b\", $(bar)\nEOF\n)\"",
             "git commit -m \"$(cat <<EOF\nfeat: plain words\nEOF\n)\"",
             "git commit -m \"$(cat <<-'EOF'\nfeat: tabs\nEOF\n)\"",
             // The line itself says what stands in it.
             "V=1.2; git commit -m \"release $V\" -m \"${V}\"",
             "for f in a b; do git commit -m \"fix $f\"; done",
             "while read -r n; do git commit -m \"$n\"; done < list",
             // Read at the stop.
             "git commit -F \"$MSG\"",
             "git commit -F msg.txt",
             "make | git commit -F -",
             "git commit -C ORIG_HEAD",
         }) {
        CAPTURE(line);
        CHECK(git_stops(line).refusal.empty());
    }
    // What stands in a message is text, not a command.
    CHECK(allowed(inspect_command(
        "git commit -m \"$(cat <<'EOF'\nnever \"git stash\"\ngit push -f origin main\nEOF\n)\"",
        repo_where())));
}

TEST_CASE("guards: a path refusal never repeats the line it found", "[guards]") {
    const auto r = scan_public_text("hush " + home_path()).value_or("");
    CHECK(r.contains("line 1"));
    CHECK_FALSE(r.contains("hush"));
}

namespace {

void git_in(const lol::test::TempDir& dir, const std::string& args) {
    const auto command =
        std::format("GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 git -C '{}' -c user.name=t "
                    "-c user.email=t@example.com -c core.logAllRefUpdates=false {} >/dev/null 2>&1",
                    dir.path().string(),
                    args);
    REQUIRE(std::system(command.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
}

} // namespace

TEST_CASE("guards: a commit moves the HEAD stamp, without a reflog too", "[guards]") {
    const lol::test::TempDir repo;
    const auto git = [&](const std::string& args) { git_in(repo, args); };
    CHECK(lol::guards::head_stamp(repo.path()).empty());
    git("init -q -b main");
    git("commit -q --allow-empty -m one");
    const auto first = lol::guards::head_stamp(repo.path());
    CHECK_FALSE(first.empty());
    git("commit -q --allow-empty -m two");
    CHECK(lol::guards::head_stamp(repo.path()) != first);
    // With reftables HEAD never changes, and a commit is a new table in the list.
    const lol::test::TempDir tables;
    put(tables, ".git/HEAD", "ref: refs/heads/.invalid\n");
    put(tables, ".git/reftable/tables.list", "0x01-0x01-a.ref\n");
    const auto one = lol::guards::head_stamp(tables.path());
    put(tables, ".git/reftable/tables.list", "0x01-0x01-a.ref\n0x02-0x02-b.ref\n");
    CHECK(lol::guards::head_stamp(tables.path()) != one);
}

// ---- v1.1 rows ----------------------------------------------------------------------------------

TEST_CASE("guards: a force-push goes by the branch of the checkout it runs in", "[guards]") {
    // GF9: the main checkout is on main, a worktree of it on its own branch, and the other way.
    const lol::test::TempDir dir;
    put(dir, "main/.git/HEAD", "ref: refs/heads/main\n");
    put(dir, "main/.git/worktrees/x/HEAD", "ref: refs/heads/feat/x\n");
    put(dir,
        "main/.claude/worktrees/x/.git",
        "gitdir: " + (dir / "main/.git/worktrees/x").string());
    const auto root = dir / "main";
    const auto wt = root / ".claude/worktrees/x";
    const Where in_main{.repo_root = root, .cwd = root};
    CHECK(allowed(inspect_command("cd .claude/worktrees/x && git push --force", in_main)));
    CHECK(allowed(inspect_command("git -C .claude/worktrees/x push -f origin HEAD", in_main)));
    // In a subshell as well.
    CHECK(allowed(inspect_command("(cd .claude/worktrees/x && git push -f); git status", in_main)));
    CHECK(allowed(inspect_command("git push -f", {.repo_root = root, .cwd = wt})));
    CHECK_FALSE(allowed(inspect_command("git push --force", in_main)));
    // A subshell's cd ends with it; a cd that may not take effect leaves both places possible.
    CHECK_FALSE(allowed(
        inspect_command("(cd .claude/worktrees/x && git status); git push --force", in_main)));
    CHECK_FALSE(allowed(inspect_command("cd nowhere; git push --force", in_main)));
    put(dir, "main/.git/HEAD", "ref: refs/heads/feat/y\n");
    put(dir, "main/.git/worktrees/x/HEAD", "ref: refs/heads/main\n");
    CHECK_FALSE(allowed(inspect_command("git push -f", {.repo_root = root, .cwd = wt})));
    CHECK(allowed(inspect_command("git push -f", in_main)));
}

TEST_CASE("guards: a wait loop runs in the background or over a list given in full", "[guards]") {
    // GF15
    Where bg = repo_where();
    bg.background = true;
    for (const auto* runs : {"until pg_isready; do sleep 1; done",
                             "while ! curl -sf localhost:3000; do sleep 2; done"}) {
        CAPTURE(runs);
        CHECK(allowed(inspect_command(runs, bg)));
        const auto said = message(inspect_command(runs, repo_where()));
        CHECK(said.contains("until:"));
        CHECK(said.contains("curl -sS --retry 20 --retry-delay 1 --retry-connrefused"));
    }
    for (const auto* runs : {"for i in 1 2 3; do curl -sf localhost:3000 && break; sleep 2; done",
                             "for f in a.txt b.txt\ndo\n  sleep 1\ndone"}) {
        CAPTURE(runs);
        CHECK(allowed(inspect_command(runs, repo_where())));
    }
    CHECK(allowed(inspect_command("for i in $(seq 100); do sleep 1; done", repo_where())));
    CHECK(allowed(inspect_command("for i in $N; do sleep 1; done", repo_where())));
}

TEST_CASE("guards: words that only look like the danger run", "[guards]") {
    // GF16-17
    CHECK(allowed(inspect_command("git stash list", repo_where())));
    CHECK(allowed(inspect_command("git stash show -p stash@{0}", repo_where())));
    CHECK(allowed(inspect_command("git stash create", repo_where()))); // the stack stays
    // Built from parts: the public-tree scan rightly refuses home-like literals.
    const auto route = std::string("the app serves /ho") + "me/feed and /Us" + "ers/settings";
    CHECK_FALSE(scan_public_text(route).has_value());
    CHECK(scan_public_text("see " + home_path()).has_value()); // a path under it is a home
    const lol::test::ScopedEnv user({{"USER", "zed"}});
    CHECK(scan_public_text(std::string("logged in as /ho") + "me/zed").has_value());
}

TEST_CASE("guards: a push that deletes the default branch is refused", "[guards]") {
    const Repo repo("feat/x");
    for (const auto* refused : {"git push origin --delete main",
                                "git push origin :main",
                                "git push -d origin master",
                                "git push -qd origin main",
                                "git push --repo=elsewhere origin --delete main"}) {
        CAPTURE(refused);
        const auto v = inspect_command(refused, repo.where());
        REQUIRE_FALSE(allowed(v));
        CHECK(message(v).contains("deletes"));
    }
    CHECK(allowed(inspect_command("git push origin --delete feat/old", repo.where())));
    // One word beside `--repo` is the remote all the same: git finds no ref to delete.
    CHECK(allowed(inspect_command("git push --repo origin --delete main", repo.where())));
}

TEST_CASE("guards: a source file beside its kind at the root is the project's", "[guards]") {
    // GF13
    const lol::test::TempDir repo;
    const Where where{.repo_root = repo.path(), .cwd = repo.path()};
    put(repo, "main.go", "package main");
    put(repo, "app.py", "print(1)");
    CHECK_FALSE(redirect_write(repo.path() / "debug.go", where));
    CHECK_FALSE(redirect_write(repo.path() / "test_app.py", where));
    CHECK(redirect_write(repo.path() / "debug_dump.txt", where)); // not source: scratch
    CHECK(redirect_write(repo.path() / "scratch.cpp", where));    // no .cpp sibling
    // The first source file of its kind, too: a test the user asked for is no scratch.
    const lol::test::TempDir fresh;
    const Where empty{.repo_root = fresh.path(), .cwd = fresh.path()};
    for (const auto* name : {"test_stats.py", "debug.go", "output.ts"}) {
        CAPTURE(name);
        CHECK_FALSE(redirect_write(fresh.path() / name, empty));
    }
    CHECK(redirect_write(fresh.path() / "tmp_try.py", empty));
}

TEST_CASE("guards: a configured key is a secret in a commit and in public text", "[guards]") {
    // GF6: a key of the user's own that has no known shape.
    const std::vector<std::string> keys{"zq-9f8e7d6c5b4a39281706"};
    const lol::config::Scrubber known(keys);
    const auto line = "TOKEN = \"" + keys[0] + "\"";
    CHECK(scan_diff(diff_adding("cfg.py", line)).empty());
    const auto hits = scan_diff(diff_adding("cfg.py", line), &known);
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].kind == "configured API key");
    CHECK(scan_public_text("body " + keys[0], &known).value_or("").contains("configured API key"));
    CHECK_FALSE(scan_public_text("body " + keys[0]).has_value());
}

TEST_CASE("guards: an encrypted PEM key has two lines more before its body", "[guards]") {
    const std::string header = std::string("-----BEGIN RSA ") + "PRIVATE KEY-----";
    const std::string meta = "Proc-Type: 4,ENCRYPTED\nDEK-Info: AES-128-CBC,0123456789ABCDEF\n\n";
    const std::string body = "MIIEowIBAAKCAQEA0Z3VS5JJcds3xfn/ygWyF8PbnGy0AHB7MaQ";
    CHECK(scan_public_text(header + "\n" + meta + body).value_or("").contains("line 1"));
    const auto hits = scan_diff("diff --git a/k.pem b/k.pem\n--- /dev/null\n+++ b/k.pem\n"
                                "@@ -0,0 +1,5 @@\n+" +
                                header +
                                "\n+Proc-Type: 4,ENCRYPTED\n+DEK-Info: AES-128-CBC,0123456789ABCDEF"
                                "\n+\n+" +
                                body + "\n");
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].line == 1);
    // A header alone, then prose and a long word: a parser and its docs.
    CHECK_FALSE(scan_public_text(header + "\n\nthe header\n" + body).has_value());
    CHECK_FALSE(scan_public_text(header + "\n\n" + body).has_value());
}

TEST_CASE("guards: a PEM header and a long word further down are no key", "[guards]") {
    const std::string header = std::string("-----BEGIN RSA ") + "PRIVATE KEY-----";
    const std::string sum = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";
    const std::string file =
        "diff --git a/README.md b/README.md\n--- a/README.md\n+++ b/README.md\n";
    CHECK(
        scan_diff(file + "@@ -3,0 +4 @@\n+" + header + "\n@@ -9,0 +11 @@\n+" + sum + "\n").empty());
    CHECK(scan_diff(file + "@@ -3,2 +3,4 @@\n+" + header + "\n It starts so.\n+" + sum + "\n b\n")
              .empty());
    const auto hits = scan_diff(file + "@@ -3,2 +3,2 @@\n+" + header + "\n-a\n-b\n+" + sum + "\n");
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].line == 3);
}

TEST_CASE("guards: a configured key in one long word is found over the edge of a part",
          "[guards]") {
    const std::vector<std::string> keys{"zq9f8e7d6c5b4a39281706"};
    const lol::config::Scrubber known(keys);
    SecretScanner scanner(&known);
    scanner.feed("diff --git a/a.js b/a.js\n--- a/a.js\n+++ b/a.js\n@@ -0,0 +1 @@\n+");
    std::string line(SecretScanner::kMaxLine + 5000, 'x');
    line.replace(SecretScanner::kMaxLine - 10, keys[0].size(), keys[0]);
    scanner.feed(line);
    const auto hits = std::move(scanner).finish();
    CHECK(hits.size() == 1);
}

TEST_CASE("guards: a line of many key starts is read in one pass", "[guards]") {
    // Read to the line's end from each of its 87,000 starts, this takes minutes, not a moment.
    std::string line = "+";
    while (line.size() < SecretScanner::kMaxLine / 4) {
        line += "sk-";
    }
    const std::string head =
        "diff --git a/a.txt b/a.txt\n--- a/a.txt\n+++ b/a.txt\n@@ -0,0 +1 @@\n";
    CHECK(scan_diff(head + line + "\n").empty());
    const auto hits = scan_diff(head + line + "abcdefghijklmnopqrstuvwxyz1234567890\n");
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().line == 1);
}

TEST_CASE("guards: a PEM key in public text needs its body", "[guards]") {
    const std::string header = std::string("-----BEGIN RSA ") + "PRIVATE KEY-----";
    CHECK_FALSE(scan_public_text("the parser looks for " + header).has_value());
    CHECK(scan_public_text(header + "\nMIIEowIBAAKCAQEA0Z3VS5JJcds3xfn/ygWyF8PbnGy0AHB7MaQ\n")
              .value_or("")
              .contains("line 1"));
}

TEST_CASE("guards: gh pr create runs with a literal title and a checked body file", "[guards]") {
    // GF7: where the pr tools are off (Enterprise, a remote not named origin), this is the way.
    const lol::test::TempDir dir;
    put(dir, "tmp/lol/pr.md", "## Why\nfix the parser\n");
    put(dir, "tmp/lol/bad.md", "see " + home_path() + "\n");
    const Where where{.repo_root = dir.path(), .cwd = dir.path()};
    for (const auto* runs : {"gh pr create --title 'fix: parser' --body-file tmp/lol/pr.md",
                             "gh pr create -t 'fix: parser' -F tmp/lol/pr.md --base main",
                             "cd tmp && gh pr create --title x --body-file lol/pr.md"}) {
        CAPTURE(runs);
        CHECK(allowed(inspect_command(runs, where)));
    }
    CHECK(message(inspect_command("gh pr create --title x --body-file tmp/lol/bad.md", where))
              .contains("home directory"));
    CHECK(message(inspect_command("gh pr create --title x --body-file tmp/lol/none.md", where))
              .contains("could not read"));
    CHECK(message(inspect_command("gh pr create --title x --body-file - <<<x", where))
              .contains("pr_write"));
    // --fill publishes commit messages lol never read (the user's own, made before the run).
    for (const auto* refused : {"gh pr create --fill", "gh pr create --fill-verbose"}) {
        CAPTURE(refused);
        CHECK(message(inspect_command(refused, where)).contains("--body-file"));
    }
}
