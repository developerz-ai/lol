#include "lol/guards/guards.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdlib>
#include <format>
#include <fstream>
#include <string>
#include <variant>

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
                              std::string("git -c core.pager=cat stash list"),
                              std::string("make && git stash"),
                              std::string("x=$(git stash create)"));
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
                 std::string("for i in $(seq 1 50); do make check && break; sleep 10; done"),
                 std::string("watch -n 5 kubectl get pods"),
                 std::string("while :\ndo\n  sleep 5\ndone"),
                 std::string("while sleep 5; do make check && break; done"),
                 std::string("if true; then while true; do sleep 1; done; fi"),
                 std::string("for a in 1; do for b in 2; do echo; done; sleep 3; done"));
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
                                          "for g in b; do echo $g; done"));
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

// ---- what a commit will hold ----------------------------------------------------------------

TEST_CASE("guards: a commit after a command that may write files is refused with the split",
          "[guards]") {
    const auto build =
        commit_plan("cd sub && npm run build && git add -A && git commit -m 'feat: x' "
                    "&& git push",
                    "/r");
    CHECK(build.refusal.contains("`npm run build` may change what it holds"));
    CHECK(build.refusal.contains("1. cd sub && npm run build\n"));
    CHECK(build.refusal.contains("2. git add -A && git commit -m 'feat: x' && git push"));
    const auto tests = commit_plan("./test.py 2>&1 | tail -3; git add a && git commit -m x", "/r");
    CHECK(tests.refusal.contains("`./test.py` may change"));
    const auto file = commit_plan("cat > msg.txt <<'EOF'\nfix: a\nEOF\ngit commit -am x", "/r");
    CHECK(file.refusal.contains("`cat > msg.txt` may change"));
    const auto cmd = GENERATE(std::string("touch new.txt; git commit -am x"),
                              std::string("echo key > c.txt; git commit -qam x"),
                              std::string("echo key >>c.txt && git add c.txt && git commit -m x"),
                              std::string("cat a | tee b && git add b && git commit -m x"),
                              std::string("tr a b <<<x\ngit commit -m y"),
                              std::string("git init && git add . && git commit -m x"),
                              std::string("git add $f && git commit -m x"),
                              std::string("git add src/{a,b}.c && git commit -m x"),
                              std::string("echo y | git add -p && git commit -m x"),
                              std::string("git reset HEAD~1 && git commit -m x"),
                              std::string("git mv a b && git add b && git commit -m x"),
                              std::string("git checkout other -- a && git commit -m x"),
                              std::string("(cd sub && git add a) && git commit -m y"),
                              std::string("for f in a; do git add a; git commit -m y; done"),
                              std::string("sed -i s/a/b/ f | git commit -F -"),
                              std::string("git commit -m a; git commit -m b"),
                              std::string("bash -c 'git commit -m x'"),
                              std::string("eval git commit -m x"),
                              std::string("ls | xargs git commit -m x"),
                              std::string("cd $HOME && git commit -m x"),
                              std::string("GIT_INDEX_FILE=/tmp/i git add a && git commit -m x"),
                              std::string("git --git-dir=/tmp/g commit -m x"));
    INFO(cmd);
    const auto plan = commit_plan(cmd, "/r");
    CHECK(plan.scope != CommitScope::none);
    CHECK_FALSE(plan.refusal.empty());
}

TEST_CASE("guards: the usual chains around a commit are planned, not refused", "[guards]") {
    using Args = std::vector<std::string>;
    const auto usual =
        commit_plan("cd sub && git status --short; git add a.c 'b c.c' 2>/dev/null && "
                    "git commit -m 'fix(a): b > c' && git push -u origin fix/a",
                    "/r");
    CHECK(usual.refusal.empty());
    CHECK(usual.dir == "/r/sub");
    REQUIRE(usual.staging.size() == 1);
    CHECK(usual.staging[0].dir == "/r/sub");
    CHECK(usual.staging[0].args == Args{"add", "a.c", "b c.c"});

    const auto index = commit_plan("git reset -q HEAD -- a; git rm -r old; git restore --staged b\n"
                                   "git -C sub add c && git commit -m x",
                                   "/r");
    CHECK(index.refusal.empty());
    REQUIRE(index.staging.size() == 4);
    CHECK(index.staging[0].args == Args{"reset", "-q", "HEAD", "--", "a"});
    CHECK(index.staging[1].args == Args{"rm", "--cached", "-r", "old"}); // never deletes a file
    CHECK(index.staging[2].args == Args{"restore", "--staged", "b"});
    CHECK(index.staging[3].dir == "/r/sub");

    const auto cmd =
        GENERATE(std::string("git add -A && git commit -m x"),
                 std::string("git add a 2>&1 && git commit -m x 2>&1 | tail -3"),
                 std::string("rm -rf .venv; rmdir tmp 2>/dev/null; git add a && git commit -m x"),
                 std::string("git checkout -b fix/a && git add . && git commit -m x"),
                 std::string("echo '> now' && git diff --stat | tail -5 && git commit -am x"),
                 std::string("git add a && git commit -F - <<'EOF'\nfix: a\nEOF\ngit log -1"),
                 // it cannot change the commit that is already made
                 std::string("git commit -m x && npm run build > out.txt && touch b"));
    INFO(cmd);
    CHECK(commit_plan(cmd, "/r").refusal.empty());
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
                 Row{"-----BEGIN OPENSSH "
                     "PRIVATE KEY-----",
                     "PEM private key"},
                 Row{"-----BEGIN RSA "
                     "PRIVATE KEY-----",
                     "PEM private key"});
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
    const auto line = GENERATE(std::string("docs: set OPENAI_API_KEY=sk-..."),
                               std::string("example: sk-xxxxxxxxxxxxxxxxxxxxxxxxxxxx"),
                               std::string("const prefix = \"ghp_\";"),
                               std::string("name: task-runner-sk-helper-module-for-docs"),
                               std::string("-----BEGIN PUBLIC KEY-----"),
                               std::string("AKIA is the AWS prefix"));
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

TEST_CASE("guards: a committed .env is a hit, examples are not", "[guards]") {
    CHECK(scan_diff(diff_adding(".env", "DEBUG=1")).size() == 1);
    CHECK(scan_diff(diff_adding("app/.env.production", "DEBUG=1")).size() == 1);
    CHECK(scan_diff(diff_adding(".env.example", "API_KEY=")).empty());
    CHECK(scan_diff(diff_adding(".env.sample", "API_KEY=")).empty());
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
                               std::string("test_quick.py"),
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
    const auto l = loosened(diff_adding("src/x.ts", row.line));
    REQUIRE(l.size() == 1);
    CHECK(l[0].file == "src/x.ts");
    CHECK(l[0].line == 2);
    CHECK(l[0].what.find(row.what) != std::string::npos);
    CHECK(row.line.ends_with(l[0].text)); // trimmed: tells two of a kind apart
    CHECK_FALSE(l[0].text.starts_with(' '));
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

TEST_CASE("guards: removing a skip or an ordinary change is not loosening", "[guards]") {
    const std::string diff = "diff --git a/t.py b/t.py\n--- a/t.py\n+++ b/t.py\n@@ -1,2 +1,2 @@\n"
                             "-"
                             "@pytest.mark.skip\n+def test_ok():\n";
    CHECK(loosened(diff).empty());
}

// ---- .git/info/exclude ---------------------------------------------------------------------

TEST_CASE("guards: excludes fail outside a git repo", "[guards]") {
    const lol::test::TempDir dir;
    CHECK_FALSE(ensure_git_excludes(dir.path()));
}

TEST_CASE("guards: excludes are appended once and existing lines kept", "[guards]") {
    const lol::test::TempDir repo;
    put(repo, ".git/info/exclude", "# user line\n*.swp");
    REQUIRE(ensure_git_excludes(repo.path()));
    REQUIRE(ensure_git_excludes(repo.path()));
    CHECK(slurp(repo, ".git/info/exclude") == "# user line\n*.swp\ntmp/lol/\n.claude/worktrees/\n");
}

TEST_CASE("guards: a worktree's excludes go to the common git dir", "[guards]") {
    const lol::test::TempDir root;
    put(root, "main/.git/HEAD", "ref: refs/heads/main\n");
    put(root, "main/.git/worktrees/w/commondir", "../..\n");
    put(root, "w/.git", "gitdir: " + (root.path() / "main/.git/worktrees/w").string() + "\n");
    REQUIRE(ensure_git_excludes(root.path() / "w"));
    CHECK(slurp(root, "main/.git/info/exclude") == "tmp/lol/\n.claude/worktrees/\n");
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
                              std::string(R"x(gh pr edit 3 --body "x")x"),
                              std::string(R"x(gh pr edit 3 --title "at $(pwd)")x"),
                              std::string(R"x(gh pr edit 3 --title "at $HOME")x"),
                              std::string(R"x(gh pr edit 3 -t"at ${HOME}")x"),
                              std::string(R"x(gh pr edit 3 -b"x")x"),
                              std::string(R"x(gh pr review 3 --comment -F - <<< "at $HOME")x"),
                              std::string("gh pr comment 3 --body-file - < notes.txt"),
                              std::string("gh pr comment 3 -F=- < notes.txt"),
                              std::string("gh issue create --title t -F - <<EOF\n$(pwd)\nEOF"),
                              std::string(R"x(gh issue edit 3 --body "x")x"),
                              std::string(R"x(gh issue create --body-file b --title "$(pwd)")x"),
                              std::string(R"x(gh pr comment 3 --body "x")x"),
                              std::string(R"x(gh pr review 3 --comment -b "x")x"),
                              std::string(R"x(gh issue create --title t --body "$(cat log)")x"),
                              std::string(R"x(gh issue comment 4 --body "x")x"),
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
    CHECK(message(inspect_command(R"x(gh pr comment 1 --body "x")x", repo_where()))
              .contains(R"x(pr_write {action: "reply")x"));
    CHECK(message(inspect_command(R"x(gh issue create --body "x")x", repo_where()))
              .contains("--body-file"));
}

TEST_CASE("guards: gh reads and file-fed issue text are fine", "[guards]") {
    const auto cmd = GENERATE(std::string("gh pr view 3"),
                              std::string("gh pr edit 3 --add-label bug --title 'fix: `x`'"),
                              std::string("gh pr edit 3 --body-file tmp/lol/pr.md"),
                              std::string("gh pr comment 3 --body-file tmp/lol/c.md"),
                              std::string("gh pr comment 3 -F - <<'EOF'\nuse `x`\nEOF"),
                              std::string("gh pr review 3 --approve"),
                              std::string(R"x(gh pr edit "$PR" --add-label bug)x"),
                              std::string("gh pr list --state open"),
                              std::string("gh run view 7 --log-failed"),
                              std::string("gh issue create --title t --body-file tmp/lol/issue.md"),
                              std::string("gh api repos/o/r/pulls/3"));
    CAPTURE(cmd);
    CHECK(allowed(inspect_command(cmd, repo_where())));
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

TEST_CASE("guards: a commit moves the HEAD stamp, without a reflog too", "[guards]") {
    const lol::test::TempDir repo;
    const auto git = [&](const std::string& args) {
        const auto command =
            std::format("GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 git -C '{}' -c "
                        "user.name=t -c user.email=t@example.com -c core.logAllRefUpdates=false "
                        "{} >/dev/null 2>&1",
                        repo.path().string(),
                        args);
        REQUIRE(std::system(command.c_str()) == 0); // NOLINT(concurrency-mt-unsafe)
    };
    CHECK(lol::guards::head_stamp(repo.path()).empty());
    git("init -q -b main");
    git("commit -q --allow-empty -m one");
    const auto first = lol::guards::head_stamp(repo.path());
    CHECK_FALSE(first.empty());
    git("commit -q --allow-empty -m two");
    CHECK(lol::guards::head_stamp(repo.path()) != first);
}
