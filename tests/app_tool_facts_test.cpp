#include "lol/app/tool_facts.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

using namespace lol;
using namespace lol::app;

namespace {

provider::ToolCall call(std::string name, std::string_view args) {
    provider::ToolCall c;
    c.id = "c1";
    c.name = std::move(name);
    c.args = boost::json::parse(args).as_object();
    return c;
}

provider::ToolResult result(std::string text, bool error = false) {
    return {.call_id = "c1", .content = std::move(text), .is_error = error};
}

} // namespace

TEST_CASE("app facts: what is no PR, edit or check is not reported as one", "[app]") {
    const auto bash = [](std::string_view command) {
        return call("bash", R"({"command":")" + std::string{command} + "\"}");
    };
    CHECK_FALSE(pr_event(bash("gh pr create"), result("exit=1 (3 ms)\nno remote", true)));
    CHECK_FALSE(pr_event(bash("gh pr create"), result("exit=0 (3 ms)\nno url here")));
    CHECK_FALSE(pr_event(bash("gh pr merge 12 --auto"), result("exit=0 (3 ms)")));
    CHECK_FALSE(pr_event(bash("echo see gh-pr createx"), result("exit=0 (3 ms)\n/pull/3")));
    CHECK_FALSE(pr_event(call("pr_write", R"({"action":"merge"})"),
                         result("PR #12 queued to merge (state OPEN) at head abc")));
    CHECK_FALSE(edit_fact(call("edit", R"({"path":"a"})"), result("old matches 2 places", true)));
    CHECK_FALSE(check_fact(bash("cat test/x.sh"), result("exit=0 (3 ms)")));
    CHECK_FALSE(check_fact(bash("ls"), result("exit=0 (3 ms)")));
    CHECK_FALSE(check_fact(bash("make test"), result("task t1 started (pgid 9)")));
    // The exit code is another command's.
    const auto green = result("exit=0 (3 ms)");
    for (const auto* const masked : {"make test || true",
                                     "make test; echo $?",
                                     "make test | tail -5",
                                     "make test & echo started",
                                     "make test\\ntrue"}) {
        INFO(masked);
        CHECK_FALSE(check_fact(bash(masked), green));
    }
    CHECK_FALSE(pr_event(bash("gh pr merge 7 || gh pr view 7"), green));
    CHECK_FALSE(pr_event(bash("gh pr merge 7; gh pr view 7"), green));
    CHECK_FALSE(pr_event(bash("echo 'to land: gh pr merge 7'"), green));
    CHECK_FALSE(pr_event(bash("echo 'then; gh pr merge 7'"), green));
    CHECK_FALSE(pr_event(bash("echo gh pr create"), result("exit=0 (3 ms)\nhttps://h/pull/3")));
    CHECK_FALSE(worth_showing(bash("make test"), result("exit=0 (3 ms)")));
    CHECK_FALSE(worth_showing(call("read", R"({"path":"a"})"), result("1 x")));
}

TEST_CASE("app facts: PRs from pr_write and from gh in bash", "[app]") {
    CHECK(pr_event(call("pr_write", R"({"action":"create","title":"t"})"),
                   result("created PR #12 https://github.com/o/r/pull/12\nnext: …")) ==
          PrEvent{.number = 12});
    CHECK(
        pr_event(call("pr_write", R"({"action":"merge"})"),
                 result("PR #12 merged: merge sha abc (head d via squash); branch deleted\nurl")) ==
        PrEvent{.number = 12, .merged = true});
    CHECK(pr_event(call("bash", R"({"command":"git push && gh pr create --fill"})"),
                   result("exit=0 (900 ms)\nhttps://github.com/o/r/pull/7\n")) ==
          PrEvent{.number = 7});
    CHECK(pr_event(call("bash", R"({"command":"gh pr merge 7 --squash"})"),
                   result("exit=0 (9 ms)")) == PrEvent{.number = 7, .merged = true});
    CHECK(pr_event(call("bash", R"({"command":"cd a && GH_HOST=h gh pr merge 7"})"),
                   result("exit=0 (9 ms)")) == PrEvent{.number = 7, .merged = true});
    // The command names none.
    CHECK(pr_event(call("bash", R"({"command":"gh pr merge --squash"})"),
                   result("exit=0 (9 ms)")) == PrEvent{.number = 0, .merged = true});
}

TEST_CASE("app facts: tool lines", "[app]") {
    const auto edit = call("edit", R"({"path":"src/x.cpp"})");
    CHECK(tool_line_of(edit, result("ok: 1 edits, +12 −3")).note == "+12 −3");
    CHECK(worth_showing(edit, result("ok: 1 edits, +12 −3")));
    const auto write = call("write", R"({"path":"a.txt"})");
    CHECK(tool_line_of(write, result("wrote 4 lines to /r/a.txt")).note == "+4");
    const auto bash = call("bash", R"({"command":"make test"})");
    const auto red = result("exit=2 (4 s)\nboom", true);
    CHECK(tool_line_of(bash, red).note == "(exit 2)");
    CHECK(tool_line_of(bash, red).output.contains("boom"));
    CHECK(worth_showing(bash, red));
    const auto merged =
        tool_line_of(call("bash", R"({"command":"gh pr merge 7"})"), result("exit=0 (9 ms)"));
    CHECK(merged.name == "PR");
    CHECK(merged.summary == "#7 merged");
    CHECK(check_fact(call("bash", R"({"command":"cd app && make test"})"), red) ==
          "cd app && make test (exit 2)"); // which one failed, when two directories have one
    for (const auto* const own : {"make test 2>&1",
                                  "make test &> out.log",
                                  "make test ARGS='a|b;c'",
                                  "make test ARGS=a\\\\;b",
                                  "make test\\n"}) {
        INFO(own);
        CHECK(check_fact(call("bash", R"({"command":")" + std::string{own} + "\"}"),
                         result("exit=0 (3 ms)")));
    }
}

namespace {

provider::ToolCall shell(std::string_view command) {
    auto c = call("bash", "{}");
    c.args["command"] = command;
    return c;
}

} // namespace

TEST_CASE("app facts: a command that takes nothing away stays behind Ctrl-O", "[app]") {
    for (const auto* const quiet : {"ls -la",
                                    "grep -rn 'rm -rf' .",
                                    "echo 'git push'; git status",
                                    "git diff && git log --oneline",
                                    "git commit -m 'rm the old one'",
                                    "git checkout main",
                                    "git checkout -b fix/v1.2",
                                    "git switch -c next",
                                    "git clean -nd",
                                    "git push --dry-run",
                                    "git reset HEAD~1",
                                    "git branch --list",
                                    "gh pr view 7",
                                    "gh pr checks 7 --watch",
                                    "gh api repos/o/r/pulls",
                                    "gh repo clone o/r",
                                    "find . -name '*.o'",
                                    "npm run build",
                                    "bash -c 'make test'",
                                    "FOO=rm make",
                                    "sudo -u rm ls",
                                    "",
                                    "'"}) {
        INFO(quiet);
        CHECK(final_commands(shell(quiet)).empty());
        CHECK_FALSE(worth_showing(shell(quiet), result("exit=0 (3 ms)")));
    }
    CHECK(final_commands(call("read", R"({"command":"rm x"})")).empty());
}

TEST_CASE("app facts: commands that delete, restore or publish are worth a line", "[app]") {
    for (const auto* const loud : {"rm -rf build",
                                   "/bin/rm x",
                                   "sudo rm x",
                                   "A=1 rm x",
                                   "git restore calc.py",
                                   "git -C app checkout -- a.py",
                                   "git checkout .",
                                   "git checkout HEAD~1 src",
                                   "git checkout -f main",
                                   "git switch --discard-changes main",
                                   "git reset --hard origin/main",
                                   "git clean -xfd",
                                   "git rm a",
                                   "git branch -D old",
                                   "git worktree remove w",
                                   "git push",
                                   "gh pr create --fill",
                                   "gh issue close 3",
                                   "gh release create v1",
                                   "gh api -X DELETE repos/o/r",
                                   "find . -name '*.o' -delete",
                                   "find . -exec rm {} +",
                                   "timeout 5 rm x",
                                   "timeout -k 2 5 rm x",
                                   "sudo -u app rm -rf x",
                                   "xargs -I {} rm {}",
                                   "gh -R o/r pr merge 7",
                                   "bash -lc 'cd a && rm -rf b'",
                                   "npm publish",
                                   "cargo publish",
                                   "docker push o/r"}) {
        INFO(loud);
        CHECK(final_commands(shell(loud)) == std::vector<std::string>{loud});
        CHECK(worth_showing(shell(loud), result("exit=0 (3 ms)")));
        CHECK(worth_showing(shell(loud), result("task t1 started (pgid 9)")));
    }
    CHECK(final_commands(shell("ls | xargs -n 1 rm -f")) ==
          std::vector<std::string>{"xargs -n 1 rm -f"});
    CHECK(final_commands(shell("for f in a b; do rm $f; done")) ==
          std::vector<std::string>{"do rm $f"});
    // Neither a comment nor a here-document quotes what follows, and what they say does not run.
    CHECK(final_commands(shell("# it's old: rm a\nls # don't; rm b\nrm c")) ==
          std::vector<std::string>{"rm c"});
    CHECK(final_commands(shell("cat > f <<'EOF'\nit's\nrm a\nEOF\nrm b")) ==
          std::vector<std::string>{"rm b"});
    CHECK(final_commands(shell("cat <<-EOF | xargs rm\n\ta's\n\tEOF\ncat <<<\"x\"; git push")) ==
          std::vector<std::string>{"xargs rm", "git push"});
    CHECK(final_commands(shell("echo $((1 << n))\nrm a")) == std::vector<std::string>{"rm a"});
}

TEST_CASE("app facts: the line names what was taken away, wherever it stands in the command",
          "[app]") {
    // As the live check ran it, under a status that hides it.
    const auto clean = shell("cd /r && git status --short && echo '=== STATUS of the whole "
                             "repository before anything is changed, with a long text ==='\n"
                             "git restore calc.py\nrm -rf __pycache__ slept.txt\ngit status");
    CHECK(tool_line_of(clean, result("exit=0 (23 ms)")).summary ==
          "git restore calc.py; rm -rf __pycache__ slept.txt");
    const auto failed = tool_line_of(clean, result("exit=1 (23 ms)", true));
    CHECK(failed.summary.starts_with("cd /r && git status")); // any part of it may have failed
    CHECK(failed.summary.ends_with(" · git restore calc.py; rm -rf __pycache__ slept.txt"));
    CHECK(failed.note == "(exit 1)");
    CHECK(tool_line_of(shell("rm x"), result("exit=1 (2 ms)", true)).summary == "rm x");
    CHECK(tool_line_of(shell("git push && rm -rf w && gh pr create --fill"),
                       result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7"))
              .summary == "#7 opened · rm -rf w");
}

TEST_CASE("app facts: what runs another command hides no deletion", "[app]") {
    for (const auto* line : {"xargs --max-procs 4 rm < l",
                             "xargs --max-args 1 rm < l",
                             "nice --adjustment 10 rm -rf x",
                             "timeout 60 sh -c 'rm -rf x'",
                             "timeout 5m rm x",
                             "timeout .5 rm x",
                             "sudo -u root rm x"}) {
        CAPTURE(line);
        CHECK(final_commands(shell(line)).size() == 1);
    }
}

TEST_CASE("app facts: next to a PR, what only looks like a plain push is named", "[app]") {
    const auto opened = result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7");
    CHECK(tool_line_of(shell("rm 'git push.log' && gh pr create --fill"), opened).summary ==
          "#7 opened · rm 'git push.log'");
    CHECK(tool_line_of(shell("git push -\\\nf && gh pr create --fill"), opened).summary ==
          "#7 opened · git push - f");
    CHECK(tool_line_of(shell("git push && gh pr create --fill"), opened).summary == "#7 opened");
}

TEST_CASE("app facts: a here-string ends no here-document", "[app]") {
    CHECK(final_commands(shell("cat <<EOF 3<<<meta\nrm draft\nEOF")).empty());
}

TEST_CASE("app facts: a command that goes on on the next line is one command", "[app]") {
    CHECK(final_commands(shell("cd app && \\\n  rm -rf \\\n    build")) ==
          std::vector<std::string>{"rm -rf build"});
    CHECK(final_commands(shell("ls | \\\nxargs rm")) == std::vector<std::string>{"xargs rm"});
    CHECK(pr_event(shell("git push && \\\n  gh pr create --fill"),
                   result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7")) == PrEvent{.number = 7});
}

TEST_CASE("app facts: what a message says does not run, and hides nothing that does", "[app]") {
    const std::string message = "git commit -m \"$(cat <<'EOF'\nDocument \"make clean; rm -rf b\"\n"
                                "Don't (ever) git push\nEOF\n)\"";
    CHECK(final_commands(shell(message)).empty());
    CHECK(final_commands(shell(message + " && git push")) == std::vector<std::string>{"git push"});
    CHECK(final_commands(shell("echo \"$(ls | (wc -l)); rm a\" && rm b")) ==
          std::vector<std::string>{"rm b"});
    // A parenthesis that never closes for this reading takes nothing away.
    CHECK(final_commands(shell("x=1; echo \"$(echo ${x%(*})\"; rm -rf a")) ==
          std::vector<std::string>{"rm -rf a"});
    CHECK(final_commands(shell("echo \"$(echo ${x//(/_})\"; rm -rf a")) ==
          std::vector<std::string>{"rm -rf a"});
    // Its text is not the line's: only where it starts.
    CHECK(final_commands(shell("gh issue create --body \"$(cat <<EOF\nlong\ntext\nEOF\n)\"")) ==
          std::vector<std::string>{"gh issue create --body \"$(cat <<EOF …"});
}

TEST_CASE("app facts: a push that deletes or forces is named next to the PR", "[app]") {
    const auto opened = result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7");
    const auto summary = [&](std::string_view push) {
        return tool_line_of(shell(std::string{push} + " && gh pr create --fill"), opened).summary;
    };
    CHECK(summary("git push -u origin x") == "#7 opened");
    for (const auto* const loud : {"git push origin --delete old",
                                   "git push origin :old",
                                   "git push --force-with-lease",
                                   "git push -f"}) {
        CHECK(summary(loud) == "#7 opened · " + std::string{loud});

        TEST_CASE("app facts: looking around does not begin the work, a first change does",
                  "[app]") {
            for (const auto& look : {call("bash", R"({"command":"git status && gh auth status"})"),
                                     call("bash", R"({"command":"git log | grep 'git commit'"})"),
                                     call("done_when", R"({"items":["x"]})"),
                                     call("task", R"({"role":"explore","prompt":"p"})"),
                                     call("read", R"({"path":"a"})")}) {
                INFO(look.name << " " << boost::json::serialize(look.args));
                CHECK_FALSE(changes_something(look));
            }
            for (const auto& change :
                 {call("edit", R"({"path":"a"})"),
                  call("write", R"({"path":"a"})"),
                  call("pr_write", R"({"action":"create"})"),
                  call("task", R"({"role":"worker","prompt":"p"})"),
                  call("bash", R"({"command":"cd a && git switch -c feat/x"})"),
                  call("bash", R"({"command":"git add -A; git commit -m x"})")}) {
                INFO(change.name << " " << boost::json::serialize(change.args));
                CHECK(changes_something(change));
            }
        }
