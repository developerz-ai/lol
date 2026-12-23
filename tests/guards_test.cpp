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
#include <string>
#include <variant>
#include <vector>

using namespace lol::guards;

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
    CHECK(commit_scope("tr a b <<<x\ngit commit -m y") == CommitScope::staged);
}

// ---- a commit runs alone
// -------------------------------------------------------------------------

TEST_CASE("guards: a commit after an edit runs, and is scanned once it is made", "[guards]") {
    // What it takes is known too late for a scan first; refusing the most common one-liner there
    // is would cost a turn each time.
    for (const auto* command : {"sed -i s/a/b/ f && git commit -qam 'fix: x'",
                                "make fmt && git add -A && git commit -m 'feat(x): y'",
                                "touch new.txt; git commit -am x; git log -1 --stat | cat",
                                "sed -i s/a/b/ f && git commit -qam x 2>&1 | tail -3",
                                "echo x >> f && git commit -qam x && git pull -q --rebase",
                                // Written after the commit, a file is in none and goes nowhere.
                                "echo a > f && git add f && git commit -qm x && echo b >> f",
                                "tr a b <<<x\ngit commit -m y",
                                "(git add a) && git commit -m y",
                                "echo K=1 > a && git add a && git commit -m x",
                                "git add \"$f\" && git commit -m x",
                                "if git add a; then git commit -m x; fi",
                                "git checkout main -- a && git commit -m x",
                                "for f in a b; do git add $f; git commit -m x; done",
                                // Stages or not, as the shell finds; nothing is staged ahead of it.
                                "git diff --cached --quiet && git add -A; git commit -m x",
                                "git diff --cached --quiet && git add -A\ngit commit -m x",
                                "git add x || git add -A; git commit -m x",
                                "git add x || git add -A && git commit -m x",
                                "echo a | git add --pathspec-from-file=- && git commit -m x"}) {
        CAPTURE(command);
        const auto plan = commit_plan(command, "/r");
        CHECK(plan.refusal.empty());
        CHECK(plan.after);
        CHECK(plan.stage.empty());
        CHECK(plan.dir == "/r");
    }
    CHECK(commit_plan("cd sub && make && git commit -am x", "/r").dir == "/r/sub");
    CHECK_FALSE(commit_plan("git add -A && git commit -m x && git push", "/r").after);
}

TEST_CASE("guards: what `git rm` takes out of a commit is not held against it", "[guards]") {
    // Scanned before, the new .env still stood in the index, and its cure was refused.
    CHECK(commit_plan("git rm --cached .env && git commit -m fix", "/r").after);
    CHECK(commit_plan("git add -A && git rm -q --cached .env && git commit -m fix", "/r").after);
    // The index holds more than the commit takes: read first, it lets no key through.
    const auto pushed = commit_plan("git rm --cached a && git commit -m fix && git push", "/r");
    CHECK(pushed.refusal.empty());
    CHECK_FALSE(pushed.after);
}

TEST_CASE("guards: a commit nobody can scan before it may be pushed is refused", "[guards]") {
    // The way out is two calls, as they were written.
    const auto edit =
        commit_plan("touch new.txt; git commit -am 'fix(x): y' | tail -1; git push && "
                    "gh pr create --fill",
                    "/r");
    CHECK(edit.refusal.ends_with("\n  1. touch new.txt; git commit -am 'fix(x): y' | tail -1\n  2. "
                                 "git push && gh pr create --fill"));
    CHECK_FALSE(edit.after);
    CHECK(edit.stage.empty()); // nothing is staged for a call that does not run
    CHECK(commit_plan("git add x || git add -A; git commit -m x && git push", "/r")
              .refusal.ends_with("\n  1. git add x || git add -A; git commit -m x\n  2. git push"));
    // What runs only on a failure is said to.
    CHECK(commit_plan("make && git commit -m x || ./recover.sh", "/r")
              .refusal.ends_with("\n  1. make && git commit -m x\n  2. only if that fails: "
                                 "./recover.sh"));
    // Nothing follows but the commit's own pipe: no second call to name.
    CHECK(commit_plan("make && git commit -m x | tee log", "/r")
              .refusal.ends_with("and this alone:\n  git commit -m x"));
    const auto cmd =
        GENERATE(std::string("make && git commit -m x && ./deploy.sh"),
                 std::string("make && git commit -m x && git checkout main"),
                 std::string("make && git -C \"$X\" commit -m x"),
                 std::string("for f in a; do git commit -m $f; done"),
                 std::string("for f in a b; do make $f; git commit -m x; git push; done"),
                 std::string("git commit -m a; git commit -m b"),
                 std::string("bash -c 'git commit -m x'"),
                 std::string("eval git commit -m x"),
                 std::string("ls | xargs git commit -m x"),
                 std::string("while true; do git commit -m x; git push; done"),
                 // Where it commits is anybody's guess.
                 std::string("cd $HOME && git commit -m x"),
                 std::string("(cd sub && make && git commit -m x)"),
                 std::string("test -d sub && cd sub; git commit -m x"),
                 std::string("true || cd sub; git commit -m x"),
                 std::string("true || cd sub && git commit -m x"),
                 std::string("true | cd sub && git commit -m x"),
                 std::string("cd sub & git commit -m x"),
                 std::string("cd sub && ls & git commit -m x"),
                 std::string("git add a & git commit -m x"),
                 std::string("make && GIT_COMMITTER_DATE=@1 git commit -m x"),
                 std::string("export GIT_DIR=/tmp/g; git commit -m x"),
                 std::string("GIT_INDEX_FILE=/tmp/i git commit -m x"),
                 std::string("git --git-dir=/tmp/g commit -m x"));
    INFO(cmd);
    const auto plan = commit_plan(cmd, "/r");
    CHECK(plan.scope != CommitScope::none);
    CHECK_FALSE(plan.refusal.empty());
    CHECK_FALSE(plan.after);
    CHECK(plan.stage.empty());
}

TEST_CASE("guards: git add and a commit in one call: staged first, then scanned", "[guards]") {
    // How every model commits: refusing it cost a turn in 8 of 25 recorded runs.
    struct Row {
        std::string_view command;
        std::string_view stage;
        std::string_view dir = "/r";
    };

    for (const auto& row :
         {Row{.command = "git add -A && git commit -m 'feat(x): y'", .stage = "git add -A"},
          Row{.command = "git add a.ts 'b c.ts' && git commit -m x && git push -u origin f",
              .stage = "git add a.ts 'b c.ts'"},
          Row{.command = "cd sub && git add src/*.ts && git commit -m x",
              .stage = "cd sub && git add src/*.ts",
              .dir = "/r/sub"},
          Row{.command = "git diff --check && git status --short && git add a && git diff "
                         "--cached --check && git commit -m x",
              .stage = "git diff --check && git status --short && git add a"},
          Row{.command = "git switch -c feat/x && git add a b && git commit -m x",
              .stage = "git add a b"},
          Row{.command = "git reset -q; git add a; git add b; git commit -m x; git log -1",
              .stage = "git reset -q && git add a && git add b"},
          Row{.command = "cd sub; git add a; git commit -m x",
              .stage = "cd sub && git add a",
              .dir = "/r/sub"},
          Row{.command = "git -C sub add a && git -C sub commit -m x",
              .stage = "git -C sub add a",
              .dir = "/r/sub"},
          // Staged whenever the commit runs: what may skip it skips the commit, too.
          Row{.command = "test -f a && git add a && git commit -m x",
              .stage = "test -f a && git add a"},
          Row{.command = "cd sub || exit 1; git add a; git commit -m x",
              .stage = "cd sub && git add a",
              .dir = "/r/sub"},
          Row{.command = "git add a && git diff --cached --quiet || git commit -m x",
              .stage = "git add a"},
          Row{.command = "git status --short; git diff --check; git add a; git commit -m x",
              .stage = "git add a"},
          Row{.command = "git status | head -5 && git add -v a | tail -1 && git commit -m x",
              .stage = "git add -v a"},
          // Nothing to stage: what follows a commit, and what only reads, changes nothing in it.
          Row{.command = "git commit -m x && git push", .stage = ""},
          Row{.command = "git commit --amend --no-edit && git push --force-with-lease",
              .stage = ""},
          Row{.command = "cd sub && git status --short && git commit -am x",
              .stage = "",
              .dir = "/r/sub"},
          Row{.command = "if ! git diff --cached --quiet; then git commit -m x; fi", .stage = ""},
          Row{.command = "git diff --cached --quiet || git commit -m x", .stage = ""},
          Row{.command = "if ! git diff --quiet; then git status; git commit -m x; fi",
              .stage = ""},
          Row{.command = "set -e; export GIT_PAGER=cat; git commit -m x", .stage = ""}}) {
        CAPTURE(row.command);
        const auto plan = commit_plan(row.command, "/r");
        CHECK(plan.refusal.empty());
        CHECK(plan.stage == row.stage);
        CHECK(plan.dir == row.dir);
        CHECK(plan.scope != CommitScope::none);
    }
}

TEST_CASE("guards: only a reset of the index runs ahead of the scan", "[guards]") {
    const lol::test::TempDir dir;
    put(dir, ".env", "A=1\n");
    const auto stage = [&dir](std::string_view reset) {
        const auto plan =
            commit_plan(std::format("git add -A && {} && git commit -m x", reset), dir.path());
        CHECK(plan.refusal.empty());
        CHECK_FALSE(plan.after);
        return plan.stage;
    };
    for (const auto* index : {"git reset -q",
                              "git reset HEAD",
                              "git reset -q .env",
                              "git reset -q -- gone.txt",
                              "git reset main -- .env",
                              "git reset HEAD~1 a b"}) {
        CAPTURE(index);
        CHECK(stage(index) == std::format("git add -A && {}", index));
    }
    // These move the branch, and the commit is measured against another one: read once it is made.
    for (const auto* branch : {"git reset --soft main",
                               "git reset main",
                               "git reset -q origin/main",
                               "git reset --soft HEAD~1",
                               "git reset --soft HEAD~1 --",
                               "git reset @{u}"}) {
        CAPTURE(branch);
        const auto line = std::format("{} && git add -A && git commit -m x", branch);
        CHECK(commit_plan(line, dir.path()).after);
        CHECK(
            commit_plan(line + " && git push -f origin feat/x", dir.path())
                .refusal.ends_with(std::format("\n  1. {}\n  2. git push -f origin feat/x", line)));
    }
}

TEST_CASE("guards: a new branch made quietly may stand before the commit and its push",
          "[guards]") {
    // `-q` alone cost a run a turn: the whole closing line was refused.
    const auto line = [](std::string_view checkout) {
        return commit_plan(std::format("{} && git add a && git commit -m x && git push", checkout),
                           "/r");
    };
    for (const auto* harmless : {"git checkout -b x",
                                 "git checkout -q -b x",
                                 "git checkout --quiet -b x",
                                 "git checkout -b x -q",
                                 "git checkout -b x --quiet"}) {
        CAPTURE(harmless);
        const auto plan = line(harmless);
        CHECK(plan.refusal.empty());
        CHECK(plan.stage == "git add a");
    }
    // These can change what the commit takes.
    for (const auto* other : {"git checkout -q -b x origin/main",
                              "git checkout -b x origin/main -q",
                              "git checkout -q -B x",
                              "git checkout -q -f -b x",
                              "git checkout -f -b x",
                              "git checkout -q -m -b x",
                              "git checkout -m -b x",
                              "git checkout -q x",
                              "git checkout -b -q"}) {
        CAPTURE(other);
        CHECK_FALSE(line(other).refusal.empty());
    }
}

TEST_CASE("guards: a commit alone, after cd or with -C, is planned in its directory", "[guards]") {
    CHECK(commit_plan("ls && git log", "/r").scope == CommitScope::none);
    const auto plain = commit_plan("git commit -m x", "/r");
    CHECK(plain.refusal.empty());
    CHECK(plain.dir == "/r");
    const auto cd = commit_plan("cd sub && git commit -am x", "/r");
    CHECK(cd.refusal.empty());
    CHECK(cd.scope == CommitScope::all);
    CHECK(cd.dir == "/r/sub");
    const auto c = commit_plan("git -C ../other commit -m x", "/r/a");
    CHECK(c.refusal.empty());
    CHECK(c.dir == "/r/other");
    for (const auto* there : {"cd -- sub && git commit -m x", "cd -P sub && git commit -m x"}) {
        CAPTURE(there);
        const auto options = commit_plan(there, "/r");
        CHECK(options.refusal.empty());
        CHECK(options.dir == "/r/sub");
    }
    // `..` behind a link: git goes where the kernel does, `cd` where the name says.
    const lol::test::TempDir dir;
    put(dir, "other/repo/a", "a");
    std::filesystem::create_directory_symlink(dir / "other/repo", dir / "link");
    CHECK(commit_plan("git -C link/.. commit -m x", dir.path()).dir ==
          std::filesystem::canonical(dir / "other"));
    CHECK(commit_plan("git -C link -C .. commit -m x", dir.path()).dir ==
          std::filesystem::canonical(dir / "other"));
    CHECK(commit_plan("cd link/.. && git commit -m x", dir.path()).dir == dir.path() / "");
}

TEST_CASE("guards: a redirection is an operator, never a word of the commit", "[guards]") {
    // GF4: `2>&1` ended the commit at `&`, and the advice was `git commit -m 'fix: x' '2>'`.
    for (const auto* alone : {"git commit -m 'fix: x' 2>&1",
                              "git commit -m x >/dev/null 2>&1",
                              "git commit -m x &>log",
                              "git commit -m x 2> err.txt",
                              "cd sub && git commit -m x 2>&1"}) {
        CAPTURE(alone);
        const auto plan = commit_plan(alone, "/r");
        CHECK(plan.scope == CommitScope::staged);
        CHECK(plan.refusal.empty());
    }
    const auto split = commit_plan("make && git commit -m 'fix: x' 2>&1; git push", "/r");
    CHECK(split.refusal.contains("1. make && git commit -m 'fix: x' 2>&1\n"));
    CHECK(split.refusal.contains("2. git push"));
    CHECK_FALSE(split.refusal.contains("'2>'"));
    CHECK(commit_plan("make >build.log 2>&1 && git commit -m x", "/r").after);
    const auto said = commit_plan("cd $HOME && git commit -m x", "/r");
    CHECK(said.refusal.contains("1. cd $HOME\n  2. git commit -m x"));
}

TEST_CASE("guards: a commit's own output may go through a pipe, its input may not", "[guards]") {
    const auto tail = commit_plan("git commit -m 'fix: x' 2>&1 | tail -5", "/r");
    CHECK(tail.scope == CommitScope::staged);
    CHECK(tail.refusal.empty());
    const auto fed = commit_plan("ls a | git commit --pathspec-from-file=- -m x", "/r");
    CHECK(fed.after);
    // Everyday output plumbing elsewhere is no business of the guards.
    for (const auto* runs : {"make 2>&1 | tail -20",
                             "npm test >/dev/null 2>&1 && echo ok",
                             "ls &>/dev/null",
                             "git log --oneline | head -5"}) {
        CAPTURE(runs);
        CHECK(allowed(inspect_command(runs, repo_where())));
        CHECK(commit_plan(runs, "/r").scope == CommitScope::none);
    }
}

// ---- commits ------------------------------------------------------------------------------------

TEST_CASE("guards: commit scope", "[guards]") {
    CHECK(commit_scope("ls -la") == CommitScope::none);
    CHECK(commit_scope("git log --format=commit") == CommitScope::none);
    CHECK(commit_scope("git commit -m 'fix: a'") == CommitScope::staged);
    CHECK(commit_scope("git commit -m 'add -a flag'") == CommitScope::staged);
    CHECK(commit_scope("git add x && git commit") == CommitScope::staged);
    CHECK(commit_scope("git commit -am 'wip'") == CommitScope::all);
    CHECK(commit_scope("git commit --all -m x") == CommitScope::all);
    CHECK(commit_scope("git commit -a") == CommitScope::all);
    CHECK(commit_scope("git commit -ma") == CommitScope::staged);
    CHECK(commit_scope("git commit -S0xabcd1234 -m update") == CommitScope::staged);
    CHECK(commit_scope("git -C sub commit -a -m x") == CommitScope::all);
}

TEST_CASE("guards: a commit of paths takes the working tree, not the index", "[guards]") {
    CHECK(commit_scope("git commit -m update -- config.txt") == CommitScope::all);
    CHECK(commit_scope("git commit -m update config.txt") == CommitScope::all);
    CHECK(commit_scope("git commit --only -m x a.txt") == CommitScope::all);
    CHECK(commit_scope("git commit -i -m x a.txt") == CommitScope::all);
    CHECK(commit_scope("git commit --pathspec-from-file=list -m x") == CommitScope::all);
    CHECK(commit_scope("git commit --author 'A <a@b>' -m x") == CommitScope::staged);
    CHECK(commit_scope("git commit -m x --") == CommitScope::staged);
}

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

TEST_CASE("guards: key-looking text that is not a key passes", "[guards]") {
    const auto line =
        GENERATE(std::string("docs: set OPENAI_API_KEY=sk-..."),
                 std::string("example: sk-xxxxxxxxxxxxxxxxxxxxxxxxxxxx"),
                 std::string("const prefix = \"ghp_\";"),
                 std::string("name: task-runner-sk-helper-module-for-docs"),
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
    // A key in the file a comment is made of; a file lol cannot read is gh's to tell.
    const lol::test::TempDir dir;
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
    CHECK(commit_plan(commits, dir.path(), &known).refusal.contains("configured API key"));
    CHECK(commit_plan(commits, dir.path()).refusal.empty());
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
    // What runs ahead of the scan ends where the comment starts.
    const auto plan = commit_plan("git add a # the new one\ngit commit -m x # ok", "/r");
    CHECK(plan.refusal.empty());
    CHECK(plan.stage == "git add a");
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
    CHECK(commit_plan(other + "git commit -F - < b.md", dir.path()).after);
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

TEST_CASE("guards: a commit message is read as git will record it", "[guards]") {
    const lol::test::TempDir dir;
    put(dir, "msg.txt", "fix: from the run before\n");
    const std::string trailer = " --trailer 'Notes: " + home_path() + "'";
    CHECK(commit_plan("git commit -m x" + trailer, dir.path()).refusal.contains("home directory"));
    CHECK(commit_plan("git commit -m x --trailer=\"At: $PWD\"", dir.path())
              .refusal.contains("shell substitution"));
    // Written in the same call: that text, not the file of before.
    CHECK(commit_plan("cat > msg.txt <<'EOF'\nsee " + home_path() + "\nEOF\ngit commit -F msg.txt",
                      dir.path())
              .refusal.contains("home directory"));
    // In words nobody can read yet, or not there yet: read from the commit once it is made.
    put(dir, "old.txt", "see " + home_path() + "\n");
    for (const auto* later : {"./notes.sh > old.txt && git commit -F old.txt",
                              "./notes.sh && git commit -F none.txt",
                              "make | git commit -F -"}) {
        CAPTURE(later);
        CHECK(commit_plan(later, dir.path()).after);
        CHECK(commit_plan(later, dir.path()).refusal.empty());
    }
    // The message of another commit, too: a push waits for that.
    for (const auto* again : {"git commit -C ORIG_HEAD",
                              "git commit -qc HEAD~1",
                              "git commit --reuse-message=abc",
                              "git commit --reedit-message abc"}) {
        CAPTURE(again);
        CHECK(commit_plan(again, dir.path()).after);
        CHECK(commit_plan(std::format("{} && git push", again), dir.path())
                  .refusal.ends_with(std::format("\n  1. {}\n  2. git push", again)));
    }
    CHECK_FALSE(commit_plan("git commit -m 'C'", dir.path()).after);
    CHECK(commit_plan("git commit -F old.txt", dir.path()).refusal.contains("home directory"));
    CHECK(commit_plan("git commit -F none.txt", dir.path()).refusal.contains("cannot check it"));
}

TEST_CASE("guards: a commit message with a substitution or a home path is refused", "[guards]") {
    lol::test::TempDir dir;
    const auto subst = commit_plan(R"x(git commit -m "status: $(bin/check)")x", dir.path());
    CHECK(subst.refusal.contains("shell substitution"));
    const auto home = commit_plan("git commit -m 'see " + home_path() + "'", dir.path());
    CHECK(home.refusal.contains("home directory"));
    CHECK(commit_plan("git commit -m 'fix: plain words'", dir.path()).refusal.empty());
    CHECK(commit_plan(R"x(git commit -am "${HOME}")x", dir.path()).refusal.contains("shell sub"));
    CHECK(commit_plan(R"x(git commit -m "in $HOME")x", dir.path()).refusal.contains("shell sub"));
}

TEST_CASE("guards: a message from cat and a quoted here-document is literal", "[guards]") {
    // The usual way to give a message of many lines; the shell expands nothing in it.
    const auto commit = [](std::string_view body, std::string_view open = "<<'EOF'") {
        return commit_plan(std::format("git commit -m \"$(cat {}\n{}\nEOF\n)\"", open, body), "/r");
    };
    CHECK(commit("feat: x\n\nUses `foo`, \"quotes\" and $(bar); git stash").refusal.empty());
    CHECK(commit("feat: plain words", "<<EOF").refusal.empty());
    CHECK(commit("feat: tabs", "<<-'EOF'").refusal.empty());
    CHECK(commit("see " + home_path()).refusal.contains("home directory"));
    // A bare delimiter lets the shell in, and so does a command in between.
    CHECK(commit("in $HOME", "<<EOF").refusal.contains("shell substitution"));
    CHECK(commit("feat: x", "<<'EOF' | sed s/x/y/").refusal.contains("shell substitution"));
    CHECK(commit_plan("git commit -m \"$(cat msg.txt)\"", "/r").refusal.contains("shell sub"));
    // What stands in it is text, not a command.
    CHECK(allowed(inspect_command(
        "git commit -m \"$(cat <<'EOF'\nnever \"git stash\"\ngit push -f origin main\nEOF\n)\"",
        repo_where())));
}

TEST_CASE("guards: a commit message file is scanned like an inline message", "[guards]") {
    lol::test::TempDir dir;
    std::ofstream(dir.path() / "bad.txt") << "fix: x\n\nsee " << home_path() << "\n";
    std::ofstream(dir.path() / "good.txt") << "fix: `x` and $(y)\n";
    CHECK(commit_plan("git commit -F bad.txt", dir.path()).refusal.contains("line 3"));
    CHECK(commit_plan("git commit --file=bad.txt", dir.path()).refusal.contains("line 3"));
    CHECK(commit_plan("git commit -F good.txt", dir.path()).refusal.empty());
    CHECK(commit_plan("git commit -F " + (dir / "good.txt").string(), "/r").refusal.empty());
    // A file lol cannot read as the shell would name it is refused, never skipped.
    CHECK(commit_plan("git commit -F missing.txt", dir.path()).refusal.contains("cannot check"));
    CHECK(commit_plan("git commit -F \"$MSG\"", dir.path()).refusal.contains("cannot check"));
    const lol::test::ScopedEnv home({{"HOME", dir.path().c_str()}});
    CHECK(commit_plan("git commit -F ~/bad.txt", "/r").refusal.contains("line 3"));
}

TEST_CASE("guards: a commit message from a here-document is checked", "[guards]") {
    CHECK(commit_plan("git commit -F - <<'EOF'\nfix: `x` and $(y)\nEOF\n", "/r").refusal.empty());
    CHECK(commit_plan("git commit -F - <<EOF\nfix: $(pwd)\nEOF\n", "/r")
              .refusal.contains("shell substitution"));
    CHECK(commit_plan("git commit -F - <<'EOF'\nsee " + home_path() + "\nEOF\n", "/r")
              .refusal.contains("home directory"));
    // Any other standard input is text lol cannot read: refused, not skipped.
    for (const auto* cmd : {"git commit -F - < msg.txt", "git commit -F - <<< 'fix: x'"}) {
        CAPTURE(cmd);
        CHECK(commit_plan(cmd, "/r").refusal.contains("cannot check"));
    }
}

TEST_CASE("guards: a path refusal never repeats the line it found", "[guards]") {
    const auto r = scan_public_text("hush " + home_path()).value_or("");
    CHECK(r.contains("line 1"));
    CHECK_FALSE(r.contains("hush"));
}

TEST_CASE("guards: literal code in a commit message and a path argument are fine", "[guards]") {
    const auto cmd = GENERATE(std::string("git commit -m 'fix: `foo` reads ${HOME} and $(pwd)'"),
                              std::string(R"x(git commit -m "fix: \`foo\` reads \${HOME}")x"),
                              std::string("git commit -m 'fix: x' -- \"$FILE\""),
                              std::string("git commit -m 'costs $5'"),
                              "git commit -m 'fix: x' -- " + home_path() + "/repo/a.cpp");
    CAPTURE(cmd);
    CHECK(commit_plan(cmd, "/r").refusal.empty());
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

TEST_CASE("guards: a push is from the repository git finds, or from any", "[guards]") {
    using lol::guards::pushed_from;
    using lol::guards::repo_of;
    const lol::test::TempDir dir;
    git_in(dir, "init -q -b main");
    git_in(dir, "commit -q --allow-empty -m one");
    git_in(dir, "clone -q --bare . inner.git"); // it has no `.git`, and lies in one that has
    git_in(dir, "-C inner.git worktree add -q ../wt -b side");
    put(dir, "sub/.git/config", ""); // git takes it for no repository, and looks further up
    put(dir, "~/wt/a", "");          // so a `~` may be this one, in quotes, or the home directory
    const auto& root = dir.path();
    const auto outer = repo_of(root);
    const auto inner = repo_of(root / "wt");
    CHECK(inner != outer);
    CHECK(repo_of(root / "inner.git") == inner);
    CHECK(repo_of(root / "inner.git/refs") == inner);
    CHECK(repo_of(root / ".git/refs") == outer);
    CHECK(repo_of(root / "sub") == outer);

    using Dirs = std::vector<std::filesystem::path>;
    CHECK(pushed_from("echo git push && git log", root).empty());
    CHECK(pushed_from("git push", root) == Dirs{outer});
    CHECK(pushed_from("git -C wt push", root) == Dirs{inner});
    CHECK(pushed_from("cd inner.git && git push --all", root) == Dirs{outer, inner});
    // As the shell expands it, where nothing else can be meant.
    const char* const home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe)
    REQUIRE(home != nullptr);
    const auto at_home = repo_of(std::filesystem::path(home) / "x");
    CHECK(pushed_from("git -C ~/x push", root) == Dirs{at_home});
    CHECK(commit_plan("git -C ~/x commit -m a", root).dir == std::filesystem::path(home) / "x");
    CHECK(commit_plan("git -C ~/wt commit -m a", root).refusal.contains("only the shell knows"));
    CHECK_FALSE(commit_plan("cd ~/wt && git commit -m a", root).refusal.empty());
    for (const std::string& moved : {std::string("cd \"$d\" && git push"),
                                     std::string("cd sub && cd ../wt && git push"),
                                     std::string("cd - && git push"),
                                     std::string("popd; git push"),
                                     std::string("eval \"cd wt\"; git push"),
                                     std::string("git -C \"$d\" push"),
                                     std::string("git -C \"$d/..\" push"), // no `$d` is left of it
                                     std::string("git -C '~/wt' push"),
                                     std::string("git -C ~root push"),
                                     std::string("cd '~/wt' && git push"),
                                     std::string("git --git-dir=inner.git push"),
                                     std::string("git --git-dir inner.git push"),
                                     std::string("GIT_DIR=inner.git git push"),
                                     std::string("export GIT_DIR=inner.git; git push")}) {
        INFO(moved);
        CHECK(pushed_from(moved, root) == Dirs{{}});
    }
}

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
    CHECK(commit_plan("grep -rn git commit src", "/r").scope == CommitScope::none);
    CHECK(commit_plan("rg 'git commit' docs | head", "/r").scope == CommitScope::none);
    CHECK_FALSE(commit_plan("timeout 60 git commit -m x", "/r").refusal.empty());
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
