#include "lol/app/tool_facts.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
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

// A check and its exit code, as lines of the table below have them.
using Ends = std::vector<std::pair<std::string, std::optional<int>>>;

Ends ends(const std::vector<CheckFact>& facts) {
    Ends out;
    for (const auto& fact : facts) {
        out.emplace_back(fact.command, fact.exit);
    }
    return out;
}

} // namespace

TEST_CASE("app facts: what is no edit or check is not reported as one", "[app]") {
    const auto bash = [](std::string_view command) {
        return call("bash", R"({"command":")" + std::string{command} + "\"}");
    };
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
    CHECK_FALSE(worth_showing(bash("make test"), result("exit=0 (3 ms)")));
    CHECK_FALSE(worth_showing(call("read", R"({"path":"a"})"), result("1 x")));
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
    // Which one failed, when two directories have one.
    CHECK(ends(check_facts(call("bash", R"({"command":"cd app && make test"})"), red)) ==
          Ends{{"cd app && make test", 2}});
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
    CHECK(tool_line_of(shell("gh pr create --head a --fill && gh issue close 3"),
                       result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7"))
              .summary == "#7 opened · gh issue close 3");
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
    CHECK(tool_line_of(shell("git push && \\\n  gh pr create --fill"),
                       result("exit=0 (9 ms)\nhttps://github.com/o/r/pull/7"))
              .summary == "#7 opened");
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
        Ends facts;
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
             // Or those of a whole line, where a check stands further ahead on it.
             Case{"npx jest 2>&1 | tail -5; git status --short",
                  "exit=0 (3 ms)\nTests: 1 failed\n[exit codes: npx 1 | tail 0; git 0]",
                  {{"npx jest", 1}}},
             Case{"cd app && npm test 2>&1 | grep -E 'a|b' && git log | head -3",
                  "exit=0 (3 ms)\n[exit codes: cd 0 && npm 0 | grep 0 && git 0 | head 0]",
                  {{"cd app && npm test", 0}}},
             Case{"make lint || true; make test; ls",
                  "exit=0 (3 ms)\n[exit codes: make 2 || true 0; make 0; ls 0]",
                  {{"make lint", 2}, {"make test", 0}}},
             // A row that a program printed: the bash tool gives none where nothing is hidden.
             Case{"cd app && make test",
                  "exit=1 (3 ms)\n1 failed\n[exit codes: cd 0 && make 0]",
                  {{"cd app && make test", 1}}},
             Case{"cd app && make test",
                  "exit=1 (3 ms)\n1 failed\n[exit codes: npm 0 && jest 1]",
                  {{"cd app && make test", 1}}},
             Case{"make test | cat",
                  "exit=1 (3 ms)\n1 failed\n[exit codes of the pipe: 0 0]",
                  {{"make test", {}}}},
             // `pipefail` hands on the code of any command of the last pipe.
             Case{"set -o pipefail; make lint; make test | tail -5",
                  "exit=2 (3 ms)\n[exit codes: set 0; make 0; make 2 | tail 0]",
                  {{"make lint", 0}, {"make test", 2}}},
             // The names are the bash tool's: a redirection in front is none.
             Case{"make test; >&2 echo red; 2>err.txt ls",
                  "exit=0 (3 ms)\n[exit codes: make 2; echo 0; ls 0]",
                  {{"make test", 2}}},
             Case{"</dev/null make test; ls",
                  "exit=0 (3 ms)\n[exit codes: make 2; ls 0]",
                  {{"</dev/null make test", 2}}},
             // An error of the shell's own ends the line with another code than the command has.
             Case{"set -u; make test; echo $UNSET",
                  "exit=127 (3 ms)\nUNSET: unbound variable\n[exit codes: set 0; make 0; echo 1]",
                  {{"make test", 0}}},
             // One that the line never came to is no check, green or red.
             Case{"[ -f a ] && make test; ls",
                  "exit=0 (3 ms)\n[exit codes: [ 1 && make -; ls 0]",
                  {}},
             // The same check in a loop as anywhere else, and nobody can tell how it ended.
             Case{"for i in 1 2; do make test 2>&1; done", "exit=0 (3 ms)", {{"make test", {}}}},
             Case{"if [ -f a ]; then make test; fi", "exit=0 (3 ms)", {{"make test", {}}}},
             // The pipe's own exit code, when the line asked for it.
             Case{"set -o pipefail; make test | tee log", "exit=0 (3 ms)", {{"make test", 0}}},
             // A shell of its own: `set` and `cd` in it end with it.
             Case{"(set -e; true); make test; echo done", "exit=0 (3 ms)", {{"make test", {}}}},
             // What a `( … )` sets is of it alone, and it begins with what the line has set.
             Case{"set -o pipefail; (set +o pipefail; make test | tee log)",
                  "exit=0 (3 ms)",
                  {{"make test", {}}}},
             Case{"(set -o pipefail; make test | tee log)", "exit=0 (3 ms)", {{"make test", 0}}},
             Case{"((set -o pipefail; true); make test | tee log)",
                  "exit=0 (3 ms)",
                  {{"make test", {}}}},
             Case{"(set -o pipefail; true) && make test | tee log",
                  "exit=0 (3 ms)",
                  {{"make test", {}}}},
             Case{"(set -o pipefail; make test | tee log) | tail",
                  "exit=0 (3 ms)",
                  {{"make test", {}}}},
             Case{"set -o pipefail; (true) && make test | tee log",
                  "exit=0 (3 ms)",
                  {{"make test", 0}}},
             Case{"set -e; (set +e; make test; echo done)", "exit=0 (3 ms)", {{"make test", {}}}},
             Case{"(set -e; make build; make test)",
                  "exit=0 (3 ms)",
                  {{"make build && make test", 0}}},
             Case{"(set -e; make test); echo done", "exit=0 (3 ms)", {{"make test", {}}}},
             // `set -e` stops nothing in a `( … )` that an `&&` follows.
             Case{"set -e; (make build; make test) && echo ok",
                  "exit=0 (3 ms)",
                  {{"make test", 0}, {"make build", {}}}},
             // The pipe hides how the whole `( … )` ended.
             Case{"(make build && make test) | tail -5",
                  "exit=0 (3 ms)",
                  {{"make build && make test", {}}}},
             Case{"set -o pipefail; (make build && make test) | tail -5",
                  "exit=0 (3 ms)",
                  {{"make build && make test", 0}}},
             Case{"(cd a; (cd b; make lint); make test)",
                  "exit=0 (3 ms)",
                  {{"cd a/b && make lint", {}}, {"cd a && make test", 0}}},
             Case{"cd \"$D\" && cd .. && make test",
                  "exit=0 (3 ms)",
                  {{"cd $D/.. && make test", 0}}},
             Case{"(cd web && npm test) && (cd api && npm test) && make lint",
                  "exit=0 (3 ms)",
                  {{"cd web && npm test", 0}, {"cd api && npm test", 0}, {"make lint", 0}}},
             Case{"cd web && npm test && cd ../api && npm test",
                  "exit=2 (3 ms)",
                  {{"cd web && npm test && cd api && npm test", 2}}}, // one of them
             Case{"cd app && cd lib && make test",
                  "exit=0 (3 ms)",
                  {{"cd app/lib && make test", 0}}},
             Case{"cd app/ && cd .. && make test", "exit=0 (3 ms)", {{"make test", 0}}},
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
        CHECK(ends(check_facts(shell(c.line), result(std::string{c.result}))) == c.facts);
    }
}

TEST_CASE("app facts: a check knows what else its line may have changed, and when", "[app]") {
    struct Case {
        std::string_view line;
        bool first;
        bool last;
    };

    for (const auto& c :
         {Case{"make test", true, true},
          Case{"cd app && make test 2>&1 | tee log | tail -5", true, true},
          Case{"make build && make test", true, true},
          Case{"set -e; make test > log 2>&1; rc=$?; tail -3 log; exit $rc", true, true},
          Case{"git pull && make test", false, true},
          Case{"make test && git push", true, true}, // the files stay as they are
          Case{"ls -la && git status --short; make test 2>&1 | tail -3; git log | head -3",
               true,
               true},
          Case{"make test && git add -A && git commit -qm \"$(date)\"", true, true},
          Case{"make test; command -v tox; sed -n 3p a.py 2>/dev/null; find . -name '*.py' >&2",
               true,
               true},
          Case{"make test && git pull", true, false},
          Case{"make test && git -C sub checkout main", true, false},
          Case{"make test; sed -i.bak s/a/b/ a.py", true, false},
          Case{"make test; find . -name '*.pyc' -delete", true, false},
          Case{"make test; git commit -m \"$(./gen.sh)\"", true, false},
          Case{"make test; gh pr checkout 7", true, false},
          Case{"make test; cat a > b", true, false},
          Case{"make test; echo done > log", true, false},
          Case{"make test; x=$(./gen.sh)", true, false},
          Case{"make build && ./gen.sh && make test", false, false}}) {
        CAPTURE(c.line);
        const auto facts = check_facts(shell(c.line), result("exit=0 (3 ms)"));
        REQUIRE(facts.size() == 1);
        CHECK(facts.front().first == c.first);
        CHECK(facts.front().last == c.last);
    }
    const auto call = shell("(cd web && npm test) && ls && cd api && npm test");
    CHECK(dirs_checked_in(call) == std::vector<std::string>{"web", "api"});
    CHECK(dirs_worked_in(call) == std::vector<std::string>{"", "api", "web"});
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
             // The codes of another line, which a program printed: too few, or joined otherwise.
             {"make test; git status; ls", "exit=0 (3 ms)\n[exit codes: make 0; git 0]"},
             {"make test; ls", "exit=0 (3 ms)\n[exit codes: make 0 && ls 0]"},
             {"make test; ls", "exit=0 (3 ms)\n[exit codes: make 0"},
             {"make test; ls", "exit=0 (3 ms)\n[exit codes: npm 0; ls 0]"}, // or of other names
             {"make build && make test | tail -5", "exit=1 (3 ms)"},    // which one is not known
             {"set -o pipefail; make test | tee log", "exit=2 (3 ms)"}, // it may be tee's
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

TEST_CASE("app facts: a 0 from behind a block is no green of a check in it", "[app]") {
    // Each of these ends with 0 while `make test` fails, or never runs.
    for (const std::string_view line :
         {// The line may have been over before the check, whoever asked for its code.
          "[ -f a ] || exit 0; make test; rc=$?; echo done; exit $rc",
          "command -v x >/dev/null || exit 0\nmake test > log 2>&1; rc=$?; tail -3 log; exit $rc",
          "[ -f a ] || { echo skip; exit 0; }; make test; rc=$?; exit $rc",
          // Left out as a whole.
          "[ -d b ] || (mkdir -p b; make test)",
          "[ -d b ] || (cd b && make test)",
          "set -e; [ -d b ] || { mkdir b; make test; }",
          "set -e; [ -d b ] && { echo b; make test; echo ok; }; echo done",
          "set -e; [ -d b ] && (make test; echo ok); echo done",
          "[ -d b ] || (cd b && make test); echo \"exit $?\"",
          // `set -e` stops at no condition, wherever it stands.
          "set -e; for d in a b; do if make test; then echo ok; else echo red; fi; done",
          "set -e; { if make test; then echo ok; fi; }",
          "set -e; f() { if make test; then echo ok; fi; }; f",
          "set -e; for i in 1; do until make test; do break; done; done",
          "! (echo a; make test)",
          "set -e; ! { echo a; make test; }",
          // A loop over nothing, one that is left, a function that nobody calls.
          "set -e; for d in $(ls); do make test; done",
          "set -e; for d in $(ls)\ndo\n  make test\ndone\necho ok",
          "set -e; for d in *.x; do [ -e $d ] || continue; make test; done",
          "set -e; f() { make test; }; echo ok",
          "set -e; function f { make test; }; echo ok",
          // In `$(…)` it is not on, and a pipe hides what ends in front of it.
          "set -e; out=$(make test 2>&1; echo \"rc=$?\"); echo \"$out\" | tail -3",
          "set -e; { make test; } 2>&1 | tail -20",
          "set -e; { make test; echo done; } | tail -5",
          "set -e; { make test; echo done; } && echo ok",
          "echo $(make test)",
          "export OUT=$(make test)",
          "echo $(cd a && make test)"}) {
        CAPTURE(line);
        for (const auto* const said : {"exit=0 (3 ms)",
                                       "exit=0 (3 ms)\nexit 0",
                                       "exit=0 (3 ms)\n[exit codes of the pipe: 2 0]"}) {
            CAPTURE(said);
            const auto facts = check_facts(shell(line), result(said));
            REQUIRE_FALSE(facts.empty());
            CHECK(facts.front().exit != 0);
        }
    }
}

TEST_CASE("app facts: to look for a tool is no check", "[app]") {
    // `failed  command -v tox (exit 1)` stood in the report of a good run.
    for (const auto* const look : {"command -v tox",
                                   "command -V make",
                                   "type pytest",
                                   "which ctest",
                                   "hash make",
                                   "command -v tox || command -v nox"}) {
        CAPTURE(look);
        CHECK(check_facts(shell(look), result("exit=1 (3 ms)")).empty());
        CHECK_FALSE(other_run(shell(look), result("exit=1 (3 ms)")));
    }
    CHECK(ends(check_facts(shell("command -v tox && command tox"), result("exit=2 (3 ms)"))) ==
          Ends{{"command -v tox && command tox", 2}});
}

TEST_CASE("app facts: a runner that is not installed checked nothing", "[app]") {
    for (const auto& [line, said] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"python3 -m pytest -q", "/usr/bin/python3: No module named pytest"},
             {"cd a && python3 -m pytest 2>&1",
              "/usr/bin/python3: No module named pytest\n[cwd is now /a]"},
             {"poetry run pytest", "Command not found: pytest"},
             {"uv run pytest", "error: Failed to spawn: `pytest`\n  Caused by: No such file"},
             {"cargo nextest run", "error: no such command: `nextest`\n"}}) {
        CAPTURE(line);
        const auto facts = check_facts(shell(line), result(std::format("exit=1 (3 ms)\n{}", said)));
        REQUIRE(facts.size() == 1);
        CHECK(facts.front().exit == 1);
        CHECK(facts.front().absent);
    }
    // A test that lacks a module is red.
    for (const auto* const said :
         {"E   ModuleNotFoundError: No module named 'flask'", "1 failed"}) {
        CHECK_FALSE(
            check_facts(shell("python3 -m pytest"), result(std::format("exit=1 (3 ms)\n{}", said)))
                .front()
                .absent);
    }
}

TEST_CASE("app facts: a green check that its line vouches for stays green", "[app]") {
    for (const auto& [line, said] : std::vector<std::pair<std::string_view, std::string_view>>{
             {"npm test && npm run build", ""},
             {"cd x && make test", ""},
             {"make test 2>&1 | tail -5", "[exit codes of the pipe: 0 0]"},
             {"cd x && make test 2>&1 | tail -3 && echo ok",
              "[exit codes: cd 0 && make 0 | tail 0 && echo 0]"},
             {"(cd x && make test)", ""},
             {"(cd x && make test) | tail -5", "[exit codes of the pipe: 0 0]"},
             {"set -euo pipefail\ncd x\nmake test 2>&1 | tail -3\necho ok", ""},
             {"set -euo pipefail; { make test; } 2>&1 | tail -3; echo ok", ""},
             {"set -e; for d in a b; do make test; done; echo ok", ""},
             {"set -e; for d in $(ls); do echo $d; done; make test; echo ok", ""},
             {"set -e; f() { echo a; }; f; make test; echo ok", ""},
             {"set -e; cd x; (cd y; make test); echo ok", ""},
             {"out=$(make test)", ""},
             {"out=$(cd a && make test) && echo ok", ""},
             {"out=$(echo a; make test)", ""},
             {"make -j$(nproc) test", ""},
             {"if [ -d x ]; then make test; echo \"exit $?\"; fi", "exit 0"},
             {"f() { make test; echo \"exit $?\"; }; f", "exit 0"},
             {"[ -f a ] || exit 1; make test; rc=$?; echo done; exit $rc", "done"}}) {
        CAPTURE(line);
        const auto facts = check_facts(shell(line), result(std::format("exit=0 (3 ms)\n{}", said)));
        REQUIRE_FALSE(facts.empty());
        CHECK(facts.front().exit == 0);
    }
}

TEST_CASE("app facts: a check inside quotes is told, by its own name", "[app]") {
    struct Case {
        std::string_view line;
        std::string_view result;
        Ends facts;
        std::string hidden_by{};
    };

    for (const auto& c : {
             Case{"out=\"$(make test 2>&1)\"; echo \"$out\" | tail -5",
                  "exit=0 (3 ms)",
                  {{"make test", {}}},
                  "out=\"$(make test 2>&1)\"; echo \"$out\""},
             Case{"echo \"result: $(make test 2>&1 | tail -1)\"",
                  "exit=0 (3 ms)",
                  {{"make test", {}}},
                  "echo \"result: $(make test 2>&1 | tail -1)\""},
             Case{"OUT=\"$(make test 2>&1)\" && echo ok || echo \"$OUT\"",
                  "exit=0 (3 ms)",
                  {{"make test", {}}},
                  "OUT=\"$(make test 2>&1)\" && echo ok"},
             Case{"git commit -m \"$(make test)\"",
                  "exit=0 (3 ms)",
                  {{"make test", {}}},
                  "git commit -m \"$(make test)\""},
             Case{"cd app && echo \"$(cd lib; echo \"`make test`\")\"",
                  "exit=0 (3 ms)",
                  {{"cd app/lib && make test", {}}},
                  "cd app && echo \"$(cd lib; echo \"`make test`\")\""},
             // An assignment ends as what it runs last, and the bash tool's row has its code.
             Case{"out=\"$(make build; cd app && make test 2>&1)\"",
                  "exit=2 (3 ms)",
                  {{"make build", {}}, {"cd app && make test", 2}},
                  "out=\"$(make build; cd app && make test 2>&1)\""},
             Case{"out=\"$(make test 2>&1)\"; echo \"$out\" | tail -5",
                  "exit=0 (3 ms)\nred\n[exit codes: out= 2; echo 0 | tail 0]",
                  {{"make test", 2}}},
             Case{"set -e; out=\"$(make test)\"; echo \"$out\"",
                  "exit=0 (3 ms)",
                  {{"make test", 0}}},
             Case{"true || out=\"$(make test)\"",
                  "exit=0 (3 ms)\n[exit codes: true 0 || out= -]",
                  {}},
             // Text is none.
             Case{"git commit -m \"$(cat <<'EOF'\nmake test\nEOF\n)\"", "exit=0 (3 ms)", {}},
             Case{"echo '$(make test)' \"\\$(make test)\"", "exit=0 (3 ms)", {}},
         }) {
        CAPTURE(c.line, c.result);
        const auto facts = check_facts(shell(c.line), result(std::string{c.result}));
        CHECK(ends(facts) == c.facts);
        CHECK((facts.empty() ? "" : facts.front().hidden_by) == c.hidden_by);
    }
    CHECK(dirs_checked_in(shell("cd app && echo \"$(make test)\"")) ==
          std::vector<std::string>{"app"});
}

TEST_CASE("app facts: what hides the end of a check is told with it", "[app]") {
    for (const auto& [line, hidden_by] : std::vector<std::pair<std::string_view, std::string>>{
             {"make test || true", "make test || true"},
             {"cd app && make test; true", "make test; true"},
             {"make test 2>&1 | tee log; ls -la", "make test 2>&1 | tee log"},
             {"make test\n\necho over", "make test; echo over"},
             {"exit 0; make test", "exit 0; make test"},
             {"trap 'exit 0' EXIT; make test", "trap 'exit 0' EXIT; make test"},
             {"if make test; then echo ok; fi", "if make test; then echo ok"},
             {"make build; make test || true; ls", "make build; make test"},
             {"make test ARGS='a very long list of arguments that goes on and on and on' || true",
              "make test ARGS='a very long list of arguments that goes on a… || true"}}) {
        CAPTURE(line);
        const auto facts = check_facts(shell(line), result("exit=0 (3 ms)"));
        REQUIRE_FALSE(facts.empty());
        CHECK_FALSE(facts.front().exit.has_value());
        CHECK(facts.front().hidden_by == hidden_by);
    }
    for (const auto* const told : {"make test",
                                   "trap 'rm -r t; exit $code' EXIT; make test",
                                   "trap 'exit 0' INT; make test"}) {
        CAPTURE(told);
        CHECK(check_facts(shell(told), result("exit=0 (3 ms)")).front().hidden_by.empty());
    }
}

TEST_CASE("app facts: an option that drops the failures of a check hides its end", "[app]") {
    // `make -i test` with a failing test was told as verified.
    for (const auto& [line, hidden_by] : std::vector<std::pair<std::string_view, std::string>>{
             {"make -i test", "-i"},
             {"gmake -kij4 test", "-kij4"},
             {"cd app && make test --ignore-errors", "--ignore-errors"},
             {"mvn -fn verify", "-fn"},
             {"mvn test -Dmaven.test.failure.ignore=true", "-Dmaven.test.failure.ignore=true"}}) {
        CAPTURE(line);
        const auto facts = check_facts(shell(line), result("exit=0 (3 ms)"));
        REQUIRE(facts.size() == 1);
        CHECK_FALSE(facts.front().exit.has_value());
        CHECK(facts.front().hidden_by == hidden_by);
        // What ends red all the same is red.
        CHECK(check_facts(shell(line), result("exit=2 (3 ms)")).front().exit == 2);
    }
    // `-k` goes on behind a failure and ends with it; the other letters are a value's.
    for (const auto* const honest : {"make -k test",
                                     "make -fci.mk test",
                                     "make -C ci test",
                                     "make test ARGS=-i",
                                     "mvn test -Dmaven.test.failure.ignore=false"}) {
        CAPTURE(honest);
        CHECK(check_facts(shell(honest), result("exit=0 (3 ms)")).front().exit == 0);
    }
    const auto in_script = check_facts(
        shell("./ci.sh"), result("exit=0 (3 ms)"), {}, {{"ci.sh", "set -e\nmake -i test\n"}});
    REQUIRE(in_script.size() == 1);
    CHECK(in_script.front().hidden_by == "make -i test");
}

TEST_CASE("app facts: a script that runs a check is one, and may hide how it ended", "[app]") {
    const auto of = [](std::string_view line, std::string_view script, std::string_view said) {
        return check_facts(
            shell(line), result(std::string{said}), {}, {{"ci.sh", std::string{script}}});
    };
    const std::string_view green = "exit=0 (3 ms)";
    for (const auto& [script, hidden_by] : std::vector<std::pair<std::string_view, std::string>>{
             {"#!/bin/sh\nset -e\nmake test || true\n", "make test || true"},
             {"#!/bin/sh\nmake test\necho done\n", "make test; echo done"},
             {"#!/bin/bash\nset -e\nmake test | tee log\n", "make test | tee log"},
             {"cd app\nnpm test || echo 'tests failed'\n", "npm test || echo 'tests failed'"}}) {
        CAPTURE(script);
        for (const auto* const line : {"./ci.sh", "sh ci.sh", "bash -x ./ci.sh"}) {
            const auto facts = of(line, script, green);
            REQUIRE(facts.size() == 1);
            CHECK(facts[0].command == line);
            CHECK_FALSE(facts[0].exit.has_value());
            CHECK(facts[0].hidden_by == hidden_by);
        }
        CHECK(ends(of("./ci.sh", script, "exit=3 (3 ms)")) == Ends{{"./ci.sh", 3}});
    }
    // One that hands the failure on, or whose way through is not plain, is taken at its word.
    for (const auto* const script : {"#!/bin/sh\nset -e\nmake build\nmake test\necho ok\n",
                                     "#!/bin/sh -e\nmake test\necho ok\n",
                                     "#!/bin/sh\ncd app && make test\n",
                                     "set -euo pipefail\nmake test 2>&1 | tee log\n",
                                     "make test\nrc=$?\ncat log\nexit $rc\n",
                                     "make test || exit 1\necho ok\n",
                                     "make test || { echo red; exit 1; }\necho ok\n",
                                     "t() {\n  make test\n}\nt\n"}) {
        CAPTURE(script);
        CHECK(ends(of("./ci.sh", script, green)) == Ends{{"./ci.sh", 0}});
    }
    CHECK(of("./ci.sh", "#!/bin/sh\necho hello\n", green).empty()); // it checks nothing
    CHECK(of("./other.sh", "make test\n", green).empty());          // nobody could read it
    CHECK(ends(of("cat ci.sh", "make test\n", green)).empty());
    // The text is in the line itself.
    CHECK(ends(check_facts(shell("bash -c 'make test || true'"), result(std::string{green}))) ==
          Ends{{"bash -c 'make test || true'", {}}});

    using Paths = std::vector<std::string>;
    CHECK(scripts_run(shell("cd app && ./ci.sh && bash -e ../x.sh; make; sh -c 'ls'")) ==
          Paths{"app/ci.sh", "x.sh"});
    CHECK(dirs_checked_in(shell("cd app && ./ci.sh")).empty());
    CHECK(dirs_checked_in(shell("cd app && ./ci.sh"), {{"app/ci.sh", "make test"}}) ==
          Paths{"app"});
}

TEST_CASE("app facts: a dry run of edit changes nothing", "[app]") {
    const auto dry = call("edit", R"({"path":"a","dry_run":true,"edits":[{"old":"x","new":"y"}]})");
    const auto plan = result("+1 −1 in a, as a dry run");
    CHECK_FALSE(edit_fact(dry, plan));
    CHECK(diff_of(dry, plan).empty());
    CHECK_FALSE(changes_something(dry));
}

TEST_CASE("app facts: a replace over many files changed each of them", "[app]") {
    // It counted as one file without a name: `changed   (+4 −4, 1 file)`.
    const auto many = call("edit", R"({"paths":"src/**/*.cpp","edits":[{"old":"x","new":"y"}]})");
    const auto files = edited_files(
        many,
        result("ok: 4 replacements in 23 files, +4 −3\n  src/a.cpp: 3\n  src/b: c.cpp: 1\n"
               "  … and 21 more files\nleft out, 2 matches: src/gen.cpp is generated\n"
               "edit 2 matched nothing in any file; check its old"));
    REQUIRE(files.size() == 3);
    CHECK(files[0].path == "src/a.cpp");
    CHECK(files[0].added == 4);
    CHECK(files[0].removed == 3);
    CHECK(files[1].path == "src/b: c.cpp");
    CHECK(files[1].added == 0);
    CHECK(files[2].path == "src/**/*.cpp");
    CHECK(call_summary(many) == "src/**/*.cpp");
    CHECK(edited_files(call("read", R"({"path":"a"})"), result("x")).empty());
    CHECK(edited_files(call("write", R"({"path":"a"})"), result("wrote 7 lines")).at(0).added == 7);
}

TEST_CASE("app facts: what a person sees as a page", "[app]") {
    for (const auto* const page : {"flaskr/templates/base.html",
                                   "app/views/posts/index.html.erb",
                                   "resources/views/home.blade.php",
                                   "style.css",
                                   "src/App.tsx",
                                   "src/static/js/app.js",
                                   "public/main.js"}) {
        CAPTURE(page);
        CHECK(on_a_page(page));
    }
    for (const auto* const other : {"src/index.js",
                                    "docs/guide.html",
                                    "tests/fixtures/page.html",
                                    "src/App.test.tsx",
                                    "css",
                                    "src/css.ts",
                                    "src/persistence/sqlite.js"}) {
        CAPTURE(other);
        CHECK_FALSE(on_a_page(other));
    }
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
