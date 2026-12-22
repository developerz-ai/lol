#include "lol/app/tool_facts.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

// The one PR a call opened or merged.
std::optional<PrEvent> pr_event(const provider::ToolCall& c, const provider::ToolResult& r) {
    const auto events = pr_events(c, r);
    CHECK(events.size() <= 1);
    return events.empty() ? std::nullopt : std::optional{events.front()};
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
    CHECK(check_facts(bash("cat test/x.sh"), result("exit=0 (3 ms)")).empty());
    CHECK(check_facts(bash("ls"), result("exit=0 (3 ms)")).empty());
    CHECK(check_facts(bash("make test"), result("task t1 started (pgid 9)")).empty());
    // The exit code is another command's.
    const auto green = result("exit=0 (3 ms)");
    for (const auto* const masked : {"make test || true",
                                     "make test; echo $?",
                                     "make test | tail -5",
                                     "make test & echo started",
                                     "make test\\ntrue"}) {
        INFO(masked);
        for (const auto& check : check_facts(bash(masked), green)) {
            CHECK_FALSE(check.exit.has_value());
        }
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
    // The command names none: it is the one of the branch checked out.
    CHECK(
        pr_event(call("bash", R"({"command":"gh pr merge --squash"})"), result("exit=0 (9 ms)")) ==
        PrEvent{.number = 0, .merged = true, .of_branch = true});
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
    // Which one failed, when two directories have one.
    CHECK(check_facts(call("bash", R"({"command":"cd app && make test"})"), red) ==
          std::vector<CheckFact>{{"cd app && make test", 2}});
    for (const auto* const own : {"make test 2>&1",
                                  "make test &> out.log",
                                  "make test ARGS='a|b;c'",
                                  "make test ARGS=a\\\\;b",
                                  "make test\\n"}) {
        INFO(own);
        CHECK(check_facts(call("bash", R"({"command":")" + std::string{own} + "\"}"),
                          result("exit=0 (3 ms)"))
                  .size() == 1);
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
    }
}

TEST_CASE("app facts: looking around does not begin the work, a first change does", "[app]") {
    for (const auto& look : {call("bash", R"({"command":"git status && gh auth status"})"),
                             call("bash", R"({"command":"git log | grep 'git commit'"})"),
                             call("done_when", R"({"items":["x"]})"),
                             call("task", R"({"role":"explore","prompt":"p"})"),
                             call("read", R"({"path":"a"})")}) {
        INFO(look.name << " " << boost::json::serialize(look.args));
        CHECK_FALSE(changes_something(look));
    }
    for (const auto& change : {call("edit", R"({"path":"a"})"),
                               call("write", R"({"path":"a"})"),
                               call("pr_write", R"({"action":"create"})"),
                               call("task", R"({"role":"worker","prompt":"p"})"),
                               call("bash", R"({"command":"cd a && git switch -c feat/x"})"),
                               call("bash", R"({"command":"git add -A; git commit -m x"})")}) {
        INFO(change.name << " " << boost::json::serialize(change.args));
        CHECK(changes_something(change));
    }
}

TEST_CASE("app facts: a check whose exit code the shell line still tells is reported", "[app]") {
    struct Case {
        std::string_view line;
        std::string_view result;
        std::vector<CheckFact> facts;
    };

    for (const auto& c : {
             // The last list of a line is the one its exit code is of.
             Case{"cd app\nmake test", "exit=0 (3 ms)", {{"cd app && make test", 0}}},
             Case{"export CI=1; make test 2>&1", "exit=2 (3 ms)\nboom", {{"make test", 2}}},
             Case{"[ -d b ] || mkdir b; make test", "exit=0 (3 ms)", {{"make test", 0}}},
             Case{"cd a && make build &&\n  make test  # both", // a line that goes on
                  "exit=0 (3 ms)",
                  {{"cd a && make build && make test", 0}}},
             // Not the message before it: the check has to stay in the 80 columns.
             Case{"git add -A && git commit -m 'a long message, as they are' && make test",
                  "exit=0 (3 ms)",
                  {{"make test", 0}}},
             // Had it been over at `exit`, the line would have ended 1.
             Case{"cd app || exit 1; make test", "exit=0 (3 ms)", {{"cd app && make test", 0}}},
             Case{"[ -d b ] || exit 1\nmake test", "exit=0 (3 ms)", {{"make test", 0}}},
             Case{"make test && exit 0", "exit=0 (3 ms)", {{"make test", 0}}},
             Case{"exec 2>&1; make test", "exit=0 (3 ms)", {{"make test", 0}}},
             Case{"cd app || exit 1; make test", "exit=2 (3 ms)", {{"cd app && make test", 2}}},
             // A `cd` that fails says so: here none did.
             Case{"cd app; make test", "exit=0 (3 ms)\nok", {{"cd app && make test", 0}}},
             // The bash tool tells the codes of a pipe (15 § 3).
             Case{"make test 2>&1 | tail -20",
                  "exit=0 (3 ms)\n1 failed\n[exit codes of the pipe: 2 0]",
                  {{"make test", 2}}},
             Case{"make build && make test 2>&1 | grep -v ok | tail -5",
                  "exit=0 (3 ms)\n[exit codes of the pipe: 0 1 0]",
                  {{"make build && make test", 0}}},
             // The pipe's own exit code, when the line asked for it.
             Case{"set -o pipefail; make test | tee log", "exit=2 (3 ms)", {{"make test", 2}}},
             Case{"set -euo pipefail\nmake build\nmake test 2>&1 | tail -3",
                  "exit=0 (3 ms)",
                  {{"make build && make test", 0}}},
             // It goes on when what stands before an `&&` fails: only the last one is known.
             Case{"set -e; make test && echo passed; make lint",
                  "exit=0 (3 ms)",
                  {{"make lint", 0}, {"make test", {}}}},
             Case{"set -e; make test && echo passed; make lint",
                  "exit=2 (3 ms)",
                  {{"make test && echo passed && make lint", 2}}},
             // Printed by the line itself.
             Case{"make test > /tmp/log 2>&1; echo \"exit: $?\"; tail -3 /tmp/log",
                  "exit=0 (3 ms)\nexit: 1\n3 failed",
                  {{"make test", 1}}},
             Case{"make test 2>&1 | tail -5; echo \"tests=${PIPESTATUS[0]}\"",
                  "exit=0 (3 ms)\nok\ntests=0",
                  {{"make test", 0}}},
             Case{"make lint; echo \"exit $?\"; make test; echo \"exit $?\"",
                  "exit=0 (3 ms)\nexit 0\nexit 2",
                  {{"make lint", 0}, {"make test", 2}}},
             Case{"make test; echo $?", "exit=0 (3 ms)\nok\n1", {{"make test", 1}}},
             Case{"make test > log 2>&1; rc=$?; tail -3 log; exit $rc",
                  "exit=2 (3 ms)\nboom",
                  {{"make test", 2}}},
             Case{"make test | tail -3; rc=${PIPESTATUS[0]}; echo \"rc=$rc\"",
                  "exit=0 (3 ms)\nok\nrc=0",
                  {{"make test", 0}}},
         }) {
        CAPTURE(c.line);
        CHECK(check_facts(shell(c.line), result(std::string{c.result})) == c.facts);
    }
}

TEST_CASE("app facts: a check whose exit code the shell line hides has none", "[app]") {
    for (const auto& [line, said] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"make test || echo FAILED", "exit=0 (3 ms)"},
             {"true || make test", "exit=0 (3 ms)"}, // it never ran
             {"if make test; then echo ok; fi", "exit=0 (3 ms)"},
             {"! make test", "exit=0 (3 ms)"},
             {"make test & wait", "exit=0 (3 ms)"},
             {"exit 0; make test", "exit=0 (3 ms)"}, // the line was over before it
             {"exit\nmake test", "exit=0 (3 ms)"},
             {"exec true; make test", "exit=0 (3 ms)"},
             {"set -e; exit 0; make test", "exit=0 (3 ms)"},
             {"[ -f a ] || exit 0; make test", "exit=0 (3 ms)"}, // it may have been
             {"if [ -f a ]; then exit 0; fi; make test", "exit=0 (3 ms)"},
             {"exit 0; make test 2>&1 | tail -5", "exit=0 (3 ms)"},
             {"cd app || exit 1; make test", "exit=1 (3 ms)"},
             {"[ -f a ] || exit 1; make test", "exit=1 (3 ms)"},
             {"cd app; make test",
              "exit=0 (3 ms)\nbash: line 1: cd: app: No such file or directory"},
             {"cd app; make test", "exit=0 (3 ms)\nsh: 1: cd: can't cd to app"},
             {"cd app 2>/dev/null; make test", "exit=0 (3 ms)"},
             {"make test 2>&1 | tail -5", "exit=0 (3 ms)\n[exit codes of the pipe: 0 0 0]"},
             {"make test 2>&1 | tail -5; ls", "exit=0 (3 ms)\n[exit codes of the pipe: 0 0]"},
             {"make build && make test | tail -5", "exit=1 (3 ms)"}, // which one is not known
             {"set -o pipefail; set +o pipefail; make test | tail", "exit=0 (3 ms)"},
             // The program prints the same line: which one is the shell's is not known.
             {"make test; echo \"exit $?\"; ls", "exit=0 (3 ms)\nexit 0\nexit 1"},
             {"make test; echo \"exit $?\"", "exit=0 (3 ms)\n[output cut]"},
             {"make test; echo \"exit $?\" >> log", "exit=0 (3 ms)\nexit 0"},
             {"make test; echo $?; ls", "exit=0 (3 ms)\n0\na"},
         }) {
        CAPTURE(line, said);
        for (const auto& check : check_facts(shell(line), result(std::string{said}))) {
            CHECK_FALSE(check.exit.has_value());
        }
    }
}

TEST_CASE("app facts: a merge is read from the forms gh takes", "[app]") {
    const auto done = result("exit=0 (9 ms)");
    const auto merged = PrEvent{.number = 7, .merged = true};
    for (const auto* const line : {"gh pr merge --squash --delete-branch 7",
                                   "gh pr merge '#7' -s",
                                   "gh pr merge -t 'feat: 12 more' -b '' 7 --squash",
                                   "GH_TOKEN=\"$(cat t)\" gh pr merge 7",
                                   "timeout 60 gh pr merge 7 --squash",
                                   "cd a\ngh pr merge 7 --squash"}) {
        CAPTURE(line);
        CHECK(pr_event(shell(line), done) == merged);
    }
    CHECK(pr_event(shell("gh pr create --fill && gh pr merge --squash"),
                   result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7")) == merged);
    CHECK(pr_event(shell("gh api -X PUT repos/o/r/pulls/7/merge -f merge_method=squash"),
                   result("exit=0 (9 ms)\n{\"sha\":\"a\",\"merged\":true,\"message\":\"m\"}")) ==
          PrEvent{.merged = true});
    // Opened, and what came after it on the line failed.
    CHECK(pr_event(shell("git push -u origin x && gh pr create --fill && gh pr checks --watch"),
                   result("exit=1 (9 s)\nhttps://github.com/o/r/pull/7\nbuild\tfail", true)) ==
          PrEvent{.number = 7});
    CHECK_FALSE(
        pr_event(shell("gh pr create --fill && gh pr checks --watch"),
                 result("exit=1 (9 s)\na pull request for branch \"x\" into branch \"main\" "
                        "already exists:\nhttps://github.com/o/r/pull/7",
                        true)));

    for (const auto& [line, said] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"NOTE=\"gh pr merge 7\" true", ""},
             {"NOTE=\"x gh pr merge 7\" true", ""},
             {"exit 0; gh pr merge 7", ""},
             {"gh pr merge 7 --disable-auto", ""},
             {"gh pr merge 7 --squash 2>&1 | tail -3", "\nX Pull request #7 is not mergeable"},
             {"gh pr merge 7 --squash | tail -n 0", ""}, // silence is no merge
             {"true || gh pr merge 7 || true", ""},
             {"gh pr merge --help", "\nMerge a pull request"},
             {"gh api repos/o/r/pulls/7/merge", ""}}) {
        CAPTURE(line);
        CHECK_FALSE(pr_event(shell(line), result("exit=0 (9 ms)" + std::string{said})));
    }
    // GitHub answers a push with a /pull/ link of its own.
    CHECK(pr_event(shell("git push -u origin feat/x && gh pr create --fill"),
                   result("exit=0 (9 ms)\nremote: Create a pull request for 'feat/x' on GitHub by "
                          "visiting:\nremote:   https://github.com/o/r/pull/new/feat/x\n"
                          "https://github.com/o/r/pull/7")) == PrEvent{.number = 7});
    CHECK(pr_events(shell("gh pr merge 6 -s && gh pr create --fill"),
                    result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7")) ==
          std::vector<PrEvent>{{.number = 6, .merged = true}, {.number = 7}});
    // One URL and one `gh pr create`, and it is not that one's: the create failed, or never ran.
    const std::string six = "\n{\"url\":\"https://github.com/o/r/pull/6\"}";
    CHECK_FALSE(pr_event(shell("gh pr view 6 --json url && gh pr create --fill"),
                         result("exit=1 (9 ms)" + six, true)));
    for (const auto* const line :
         {"cat pr-url.txt; gh pr create --fill", "tail -1 pr-url.txt; gh pr create --fill"}) {
        CAPTURE(line);
        CHECK_FALSE(pr_event(shell(line), result("exit=1 (9 ms)" + six, true)));
    }
    CHECK_FALSE(pr_event(shell("gh pr view 6 --json url || gh pr create --fill"),
                         result("exit=0 (9 ms)" + six)));
    CHECK_FALSE(pr_event(shell("gh pr view 6 --json url && gh pr create --fill"),
                         result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/6\n"
                                "https://github.com/o/r/pull/7")));
    // The merge is of another directory's, branch's or repo's PR: which one is not known here.
    for (const auto* const line : {"gh pr create --fill && cd ../other && gh pr merge --squash",
                                   "gh pr create --fill && git switch b && gh pr merge --squash",
                                   "gh pr create --fill && gh -R o/b pr merge --squash"}) {
        CAPTURE(line);
        CHECK(pr_events(shell(line), result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7")) ==
              std::vector<PrEvent>{{.number = 7}, {.merged = true}});
    }
    for (const auto* const line : {"gh -R o/r pr merge 7",
                                   "gh pr merge -R o/r 7 -d",
                                   "gh pr merge https://github.com/o/r/pull/7 --squash"}) {
        CAPTURE(line);
        CHECK(pr_event(shell(line), done) == PrEvent{.merged = true});
    }
    // A branch or a variable names one that is not known here.
    CHECK(pr_event(shell("gh pr merge feat/x --squash"), done) == PrEvent{.merged = true});
    CHECK(pr_event(shell("gh pr merge \"$PR\" --squash"), done) == PrEvent{.merged = true});
    // It was there before: gh names it, and nothing was opened.
    CHECK_FALSE(pr_event(
        shell("gh pr create --fill"),
        result("exit=1 (9 ms)\na pull request for branch \"x\" into branch \"main\" already "
               "exists:\nhttps://github.com/o/r/pull/7",
               true)));
}

TEST_CASE("app facts: a look at a PR that says merged is a fact about it", "[app]") {
    CHECK(seen_merged(shell("gh pr view 7 --json state -q .state"),
                      result("exit=0 (9 ms)\nMERGED")) == 7);
    CHECK(seen_merged(shell("gh pr merge 7 --squash --auto; gh pr view 7 --json number,state"),
                      result("exit=0 (9 ms)\n{\"number\":7,\"state\":\"MERGED\"}")) == 7);
    CHECK(seen_merged(shell("gh pr view"),
                      result("exit=0 (9 ms)\ntitle:\tx\nstate:\tMERGED\nnumber:\t7\n")) == 7);
    CHECK(seen_merged(call("pr", R"({"pr":7})"),
                      result("verdict: merged\npr: #7 (MERGED) https://x/pull/7\nhead: abc")) == 7);

    CHECK_FALSE(seen_merged(shell("gh pr view 7 --json state"),
                            result("exit=0 (9 ms)\n{\"state\":\"OPEN\"}")));
    CHECK_FALSE(seen_merged(shell("gh pr view 7; gh pr view 8"),
                            result("exit=0 (9 ms)\nMERGED\nOPEN"))); // which one
    CHECK_FALSE(seen_merged(shell("gh pr view 7"),
                            result("exit=0 (9 ms)\ntitle:\tMERGED states\nstate:\tOPEN")));
    CHECK_FALSE(seen_merged(shell("grep MERGED log"), result("exit=0 (9 ms)\nMERGED")));
    CHECK_FALSE(seen_merged(shell("gh pr view 7 --json title,state -q '.title, .state'"),
                            result("exit=0 (9 ms)\nMERGED\nOPEN"))); // its title
    CHECK_FALSE(seen_merged(shell("gh pr view 7 -R o/b --json state -q .state"),
                            result("exit=0 (9 ms)\nMERGED"))); // another repo's
}

TEST_CASE("app facts: the worktrees a command line opens", "[app]") {
    using Paths = std::vector<std::string>;
    CHECK(opened_trees(shell("git worktree add .claude/worktrees/x -b feat/x")) ==
          Paths{".claude/worktrees/x"});
    CHECK(opened_trees(shell("cd /r && git -C . worktree add -b feat/x --quiet ../x main && ls")) ==
          Paths{"../x"});
    CHECK(opened_trees(shell("git worktree add --detach 'a b' HEAD; git worktree add c")) ==
          Paths{"a b", "c"});
    CHECK(opened_trees(shell("git worktree list; echo git worktree add x")).empty());
    CHECK(opened_trees(shell("git worktree add")).empty());
}

TEST_CASE("app facts: a check that failed behind a pipe shows as failed", "[app]") {
    const auto piped = call("bash", R"({"command":"make test 2>&1 | tail -5"})");
    const auto red = result("exit=0 (4 s)\nboom\n[exit codes of the pipe: 2 0]");
    CHECK(worth_showing(piped, red));
    CHECK_FALSE(tool_line_of(piped, red).ok);
    CHECK(tool_line_of(piped, red).note == "(exit 2)");
    // Output without a last newline, and a log named after a cut.
    for (const auto* const said :
         {"boom[exit codes of the pipe: 2 0]",
          "boom\n[exit codes of the pipe: 2 0]\nfull output: /tmp/x.log",
          "[exit codes of the pipe: 0 0]\n[exit codes of the pipe: 2 0]"}) {
        CAPTURE(said);
        CHECK(tool_line_of(piped, result(std::string{"exit=0 (4 s)\n"} + said)).note == "(exit 2)");
    }
    // A PR on the same line does not hide it.
    const auto both = tool_line_of(shell("make test; echo \"exit $?\"; gh pr create --fill"),
                                   result("exit=0 (4 s)\nexit 2\nhttps://github.com/o/r/pull/7"));
    CHECK_FALSE(both.ok);
    CHECK(both.summary == "#7 opened · make test (exit 2)");
    const auto green = result("exit=0 (4 s)\nok\n[exit codes of the pipe: 0 0]");
    CHECK_FALSE(worth_showing(piped, green));
    CHECK(tool_line_of(piped, green).ok);
}
