#include "lol/app/tool_facts.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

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
