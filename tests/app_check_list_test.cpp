#include "lol/app/check_list.hpp"
#include "lol/app/run_facts.hpp"

#include "support/app_fakes.hpp"
#include "support/tools_fakes.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;
namespace asio = boost::asio;

namespace {

struct Rig : app::test::FactsRig {
    provider::ToolCall start(std::string name, boost::json::object args) {
        return FactsRig::start("main", std::move(name), std::move(args));
    }

    void end(const provider::ToolCall& call, std::string text = "exit=0 (3 ms)") {
        FactsRig::end("main", call, std::move(text));
    }

    // `changes`: the files the command leaves with other content.
    void bash(std::string_view command, const std::vector<std::string>& changes = {}) {
        const auto call = start("bash", {{"command", command}});
        for (const auto& path : changes) {
            trees->put(path, "changed by call " + call.id);
        }
        end(call);
    }

    void write(std::string_view path) {
        end(start("write", {{"path", path}, {"content", "a"}}), "wrote 1 lines");
    }
};

using Names = std::vector<std::string>;

} // namespace

TEST_CASE("app checks: a check is old once a file changed after it, however it was changed",
          "[app]") {
    Rig r;
    r.bash("make test");
    CHECK(r.checks() == Names{"make test"});
    r.bash("cat > src/a.cpp", {"src/a.cpp"}); // as `mv`, a script or a formatter does
    CHECK(r.checks() == Names{"make test, before the last change: src/a.cpp"});
    r.bash("make test");
    CHECK(r.checks() == Names{"make test"});
    r.write("src/a.cpp");
    CHECK(r.checks() == Names{"make test, before the last change: src/a.cpp"});
    r.bash("make test");
    r.trees->put("src/b.cpp", "by the user, in an editor"); // no call of lol's at all
    CHECK(r.checks() == Names{"make test, before the last change: src/b.cpp"});
    r.trees->put("src/b.cpp", ""); // and taken back
    CHECK(r.checks() == Names{"make test"});
    for (const auto* const path : {"src/c.cpp", "src/d.cpp", "src/e.cpp"}) {
        r.write(path);
    }
    r.write("src/a.cpp");
    r.write("src/b.cpp");
    CHECK(r.checks() ==
          Names{"make test, before the last change: src/a.cpp, src/b.cpp, src/c.cpp and 2 more"});
    r.facts->begin({}); // the next run tells of its own
    CHECK(r.checks().empty());
}

TEST_CASE("app checks: a red check is no more current than a green one after the fix", "[app]") {
    Rig r;
    r.end(r.start("bash", {{"command", "make test"}}), "exit=2 (3 ms)");
    CHECK(r.checks() == Names{"make test"});
    r.write("src/a.cpp");
    CHECK(r.checks() == Names{"make test, before the last change: src/a.cpp"});
    CHECK(r.facts->checks().front().exit == 2);
}

TEST_CASE("app checks: what a check changes itself does not make it old", "[app]") {
    for (const auto* const line : {"make test",             // a snapshot, a formatter
                                   "git pull && make test", // what it brought was checked
                                   "cat > a <<'E'\nx\nE\nmake test > log 2>&1",
                                   "make fmt && make test && tail -3 log"}) {
        CAPTURE(line);
        Rig r;
        r.bash(line, {"src/a.cpp", "log"});
        const auto held = r.checks();
        REQUIRE(held.size() == 1);
        CHECK_FALSE(held.front().contains(','));
        r.write("src/a.cpp");
        CHECK(r.checks().front().ends_with(", before the last change: src/a.cpp"));
    }
    // It wrote a log, which is gone again: the files are those it began with.
    Rig r;
    r.bash("make test", {"log"});
    r.bash("rm log");
    r.trees->put("log", "");
    CHECK(r.checks() == Names{"make test"});
    // What came first is taken back: nobody checked that.
    r.bash("git pull && make test", {"src/a.cpp"});
    r.trees->put("src/a.cpp", "");
    CHECK(r.checks() == Names{"make test, before the last change: src/a.cpp"});
}

TEST_CASE("app checks: nobody can tell what a check ran on when more came after it on its line",
          "[app]") {
    for (const auto* const line : {"make test && git pull", "make test && ./gen.sh && make lint"}) {
        CAPTURE(line);
        Rig r;
        r.bash(line, {"src/a.cpp"});
        const auto held = r.checks();
        REQUIRE(held.size() == 1);
        CHECK(held.front().ends_with(
            ", not known whether it still holds: src/a.cpp changed meanwhile"));
        r.trees->put("src/b.cpp", "x");
        CHECK(r.checks().front().ends_with(", before the last change: src/b.cpp"));
    }
    Rig r; // all as it was: whatever came after changed nothing
    r.bash("make test && git add -A && git commit -qm x && git push");
    CHECK(r.checks() == Names{"make test"});
}

TEST_CASE("app checks: a change while it ran is not its own when somebody else was at work there",
          "[app]") {
    Rig r;
    const auto running = r.start("bash", {{"command", "make build"}});
    r.now += 90s;
    SECTION("an edit of another agent") {
        const auto edit = r.FactsRig::start("worker:1", "write", {{"path", "src/a.cpp"}});
        r.FactsRig::end("worker:1", edit, "wrote 1 lines");
    }
    SECTION("a command of another agent, at work before it and after") {
        Rig both;
        const auto gen = both.FactsRig::start("worker:1", "bash", {{"command", "./gen.sh"}});
        const auto check = both.start("bash", {{"command", "make build"}});
        both.trees->put("src/a.cpp", "x");
        both.now += 90s;
        both.end(check);
        both.FactsRig::end("worker:1", gen);
        CHECK(both.checks() ==
              Names{"make build, not known whether it still holds: src/a.cpp changed meanwhile"});
        return;
    }
    SECTION("one left in the background") {
        Rig alone;
        alone.end(alone.start("bash", {{"command", "./watch.sh"}, {"background", true}}),
                  "task bg_1 started (pgid 7); a reminder arrives when it exits");
        const auto check = alone.start("bash", {{"command", "make build"}});
        alone.trees->put("src/a.cpp", "x");
        alone.now += 90s;
        alone.end(check);
        CHECK(alone.checks() ==
              Names{"make build, not known whether it still holds: src/a.cpp changed meanwhile"});
        alone.facts->task_ended("bg_1", "exit=0 (9 ms)", {}); // from then on it is alone
        alone.bash("make build", {"src/b.cpp"});
        CHECK(alone.checks() == Names{"make build"});
        return;
    }
    r.end(running, "exit=0 (80000 ms)");
    CHECK(r.checks() ==
          Names{"make build, not known whether it still holds: src/a.cpp changed meanwhile"});
    CHECK(r.facts->checks().back().took == 80s); // its own, without the 10 s it waited for a slot
}

TEST_CASE("app checks: an agent that only looks, or works elsewhere, is in no check's way",
          "[app]") {
    Rig r;
    r.trees->disk["/repo/.claude/worktrees/x"];
    r.facts->on_agent(
        "worker:x", "worker", lol::agent::AgentPhase::start, "m", {".claude/worktrees/x"});
    const auto look = r.FactsRig::start("explore:1", "bash", {{"command", "git status"}});
    const auto far = r.FactsRig::start(
        "worker:x", "bash", {{"command", "./gen.sh"}}, "/repo/.claude/worktrees/x");
    r.bash("make test", {"src/a.cpp"});
    CHECK(r.checks() == Names{"make test"});
}

TEST_CASE(
    "app checks: one in the background is told once it has ended, of the files as it left them",
    "[app]") {
    const auto* const said = GENERATE(
        "task bg_1 started (pgid 7); a reminder arrives when it exits\nlog",
        "still running after 600 s; moved to the background as bg_1 (pgid 7), not killed.");
    Rig r;
    r.end(r.start("bash", {{"command", "make test"}}), said);
    CHECK(r.checks().empty()); // nobody knows its end yet
    r.now += 90s;
    SECTION("alone") {
        r.trees->put("src/a.cpp", "a snapshot");
        r.facts->task_ended("bg_1", "exit=2 (90 s)", {});
        CHECK(r.checks() == Names{"make test"});
        CHECK(r.facts->checks().front().exit == 2);
        CHECK(r.facts->checks().front().took == 90s);
        r.write("src/a.cpp");
        CHECK(r.checks() == Names{"make test, before the last change: src/a.cpp"});
    }
    SECTION("while its agent works on") {
        r.write("src/a.cpp");
        r.facts->task_ended("bg_1", "exit=0 (90 s)", {});
        CHECK(r.checks() ==
              Names{"make test, not known whether it still holds: src/a.cpp changed meanwhile"});
    }
    SECTION("over before its call was") {
        const auto quick = r.start("bash", {{"command", "make lint"}});
        r.facts->task_ended("bg_7", "exit=0 (1 ms)", {});
        r.end(quick, "task bg_7 started (pgid 9); a reminder arrives when it exits");
        r.facts->task_ended("bg_1", "exit=0 (90 s)", {});
        r.bash("make build", {"src/b.cpp"}); // nobody is at work beside it
        CHECK(r.checks() == Names{"make test, before the last change: src/b.cpp", "make build"});
    }
    SECTION("another task's end is none of its business") {
        r.facts->task_ended("bg_2", "exit=0 (90 s)", {});
        CHECK(r.checks().empty());
    }
}

TEST_CASE("app checks: when the files cannot be read the report says so, and why", "[app]") {
    Rig r;
    SECTION("before it") {
        r.trees->fails = "git is not installed";
        r.bash("make test");
        r.trees->fails.reset();
    }
    SECTION("after it") {
        const auto call = r.start("bash", {{"command", "make test"}});
        r.trees->fails = "git is not installed";
        r.end(call);
        r.trees->fails.reset();
    }
    SECTION("now") {
        r.bash("make test");
        r.trees->fails = "git is not installed";
    }
    CHECK(r.checks() == Names{"make test, not known whether it still holds: git is not installed"});
}

TEST_CASE("app checks: a check does not hold on a look from before somebody could write", "[app]") {
    Rig r;
    r.bash("make test");
    const auto standing = [&r] { return standing_text(r.facts->checks().front().standing); };
    CHECK(standing().empty()); // as it left them
    r.bash("git status");
    CHECK(standing().empty());
    r.bash("./gen.sh");
    CHECK(standing() == ", not known whether it still holds: lol did not look at the files again");
    r.facts->look({});
    CHECK(standing().empty());
}

TEST_CASE("app checks: a line without a check reads no files", "[app]") {
    Rig r;
    r.bash("ls");
    r.bash("git commit -qm x");
    r.write("src/a.cpp");
    CHECK(r.trees->reads == 0);
}

TEST_CASE("app checks: the result of the check that began later stands, whichever ends last",
          "[app]") {
    Rig r;
    const auto slow = r.start("bash", {{"command", "make test"}});
    r.write("src/a.cpp");
    r.end(r.start("bash", {{"command", "make test"}}), "exit=2 (3 ms)");
    r.end(slow);
    REQUIRE(r.checks() == Names{"make test"});
    CHECK(r.facts->checks().front().exit == 2);
}

TEST_CASE("app checks: a check run again with an end nobody knows is no longer told as passed",
          "[app]") {
    for (const auto* const again : {"make test || true",
                                    "make test && make build || true", // each of them is in doubt
                                    "cd /repo && make test || true"}) {
        CAPTURE(again);
        Rig r;
        r.bash("make test");
        r.bash("make fmt && make test");
        r.bash("make lint");
        r.bash("cd app && make test"); // another one
        r.bash(again);
        CHECK(r.checks() == Names{"make lint", "cd app && make test"});
        const auto told = r.facts->check_rows();
        REQUIRE(told.unknown.size() == 1);
        CHECK(told.unknown[0].contains("(result hidden: make "));
        r.bash("make test");
        CHECK(r.checks() == Names{"make lint", "cd app && make test", "make test"});
    }
}

TEST_CASE("app checks: one that began before it and ends after it brings no pass back", "[app]") {
    const auto* const edit = GENERATE("", "src/a.cpp");
    CAPTURE(edit);
    Rig r;
    const auto slow = r.start("bash", {{"command", "make test"}});
    if (*edit != '\0') {
        r.write(edit);
    }
    r.now += 1s;
    r.bash("make test && make build || true");
    r.end(slow);
    CHECK(r.checks().empty());
}

TEST_CASE("app checks: a later pass stands over an older line whose checks are all in it",
          "[app]") {
    const auto* const older_ends = GENERATE("exit=2 (3 ms)", "exit=0 (3 ms)");
    const bool in_order = GENERATE(true, false);
    CAPTURE(older_ends, in_order);
    Rig r;
    const auto older = r.start("bash", {{"command", "git add -A && make test"}});
    r.now += 1s;
    const auto newer = r.start("bash", {{"command", "make build && make test"}});
    r.end(in_order ? older : newer, in_order ? older_ends : "exit=0 (3 ms)");
    r.end(in_order ? newer : older, in_order ? "exit=0 (3 ms)" : older_ends);
    REQUIRE(r.checks() == Names{"make build && make test"});
    CHECK(r.facts->checks().front().exit == 0);
}

TEST_CASE("app checks: a red line stays until all of its checks pass", "[app]") {
    const auto [first, later, later_ends] =
        GENERATE(std::tuple{"make build && make test", "make test", "exit=0 (3 ms)"},
                 std::tuple{"make build && make test", "make test", "exit=2 (3 ms)"},
                 // The build may have failed before the test ran.
                 std::tuple{"make test", "make build && make test", "exit=2 (3 ms)"});
    CAPTURE(first, later, later_ends);
    Rig r;
    r.end(r.start("bash", {{"command", first}}), "exit=2 (3 ms)");
    r.now += 1s;
    r.end(r.start("bash", {{"command", later}}), later_ends);
    REQUIRE(r.checks() == Names{first, later});
    CHECK(r.facts->checks().front().exit == 2);
}

TEST_CASE("app checks: a line that failed takes the older pass of each check in it", "[app]") {
    Rig r;
    r.bash("make build && make test");
    r.now += 1s;
    r.end(r.start("bash", {{"command", "make test"}}), "exit=2 (3 ms)");
    CHECK(r.checks() == Names{"make test"});

    Rig two;
    two.bash("(cd web && npm test) && (cd api && npm test) && make lint");
    CHECK(two.checks() == Names{"cd web && npm test", "cd api && npm test", "make lint"});
    two.now += 1s;
    two.end(two.start("bash", {{"command", "(cd api && npm test) && make lint"}}), "exit=2 (3 ms)");
    CHECK(two.checks() ==
          Names{"cd web && npm test", "cd api && npm test && cd . && make lint"}); // web's stands
}

TEST_CASE("app checks: each checkout has its own results, and its own changes", "[app]") {
    Rig r;
    const std::string x = "/repo/.claude/worktrees/x";
    r.trees->disk[x];
    r.facts->on_agent(
        "worker:x", "worker", lol::agent::AgentPhase::start, "m", {".claude/worktrees/x/src/**"});
    const auto worker = [&](std::string_view command, std::string text) {
        r.FactsRig::end("worker:x",
                        r.FactsRig::start("worker:x", "bash", {{"command", command}}, x),
                        std::move(text));
    };
    r.end(r.start("bash", {{"command", "make test"}}), "exit=2 (3 ms)");
    worker("make test", "exit=0 (3 ms)"); // proves nothing of main's files
    CHECK(r.checks() == Names{"make test", "cd .claude/worktrees/x && make test"});
    CHECK(r.facts->checks().front().exit == 2);

    r.trees->put(x + "/src/a.cpp", "changed from outside it, by a command of main's");
    CHECK(r.checks() ==
          Names{"make test",
                "cd .claude/worktrees/x && make test, before the last change: src/a.cpp"});
    r.bash("cd .claude/worktrees/x && make test"); // main's look at them is the same check
    CHECK(r.checks() == Names{"make test", "cd .claude/worktrees/x && make test"});
    r.write("src/a.cpp");
    CHECK(r.checks() == Names{"make test, before the last change: src/a.cpp",
                              "cd .claude/worktrees/x && make test"});

    // One line with a check in each: every one is of its own files.
    r.bash("make test && cd .claude/worktrees/x && make test && make lint");
    r.trees->put(x + "/src/b.cpp", "b");
    CHECK(r.checks() == Names{"make test",
                              "cd .claude/worktrees/x && make test && make lint, before the last "
                              "change: src/b.cpp"});

    // A checkout that is gone says nothing about the files its check ran on.
    r.trees->disk.erase(x); // the one around it is there
    CHECK(r.checks().back().contains("make lint, not known whether it still holds: "));

    // Each directory of a line that failed is the worker's: main's pass in its own `api` stands.
    r.trees->disk[x];
    r.bash("cd api && npm test");
    worker("cd web && npm test && cd ../api && npm test", "exit=2 (3 ms)");
    const auto names = r.checks();
    REQUIRE(names.size() == 4);
    CHECK(names[2] == "cd api && npm test");
    CHECK(names[3] == "cd .claude/worktrees/x/web && npm test && "
                      "cd .claude/worktrees/x/api && npm test");
}

TEST_CASE("app checks: a check is named from the repo's root", "[app]") {
    Rig r;
    r.trees->disk["/other"];
    r.trees->disk["/repo/.claude/worktrees/x"];
    r.bash("cd /repo && make test");
    r.bash("cd /repo/app && make test");
    r.bash("cd /repo/.claude/worktrees/x && make build");
    r.bash("cd app && make lint");
    r.bash("cd /other && make test");
    CHECK(r.checks() == Names{"make test",
                              "cd app && make test",
                              "cd .claude/worktrees/x && make build", // another tree
                              "cd app && make lint",
                              "cd /other && make test"});
    // Where an earlier `cd` left the shell is where it runs.
    r.FactsRig::end("main",
                    r.FactsRig::start("main", "bash", {{"command", "make fmt"}}, "/repo/app"));
    CHECK(r.checks().back() == "cd app && make fmt");
    r.bash("cd $OUT && make e2e");
    CHECK(r.checks().back() ==
          "cd $OUT && make e2e, not known whether it still holds: it ran in a folder only the "
          "shell knows");
}

TEST_CASE("app checks: whoever asked how they stand and was stopped does not go on",
          "[app][concurrency]") {
    // Else a PR is opened after the Esc.
    Rig r;
    r.bash("make test");
    app::test::UntilStopped look;
    r.trees->on_read = std::ref(look);
    asio::io_context io;
    asio::thread_pool pool{1};
    asio::cancellation_signal esc;
    auto asked = asio::co_spawn(io,
                                checks_now(r.facts, pool.get_executor()),
                                asio::bind_cancellation_slot(esc.slot(), asio::use_future));
    REQUIRE(lol::test::run_until(io, [&look] { return look.begun(); }));
    esc.emit(asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(io, [&asked] {
        return asked.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }));
    CHECK_THROWS_AS(asked.get(), boost::system::system_error);
}

TEST_CASE("app checks: a receipt has the gate first, then the newest, and nothing private",
          "[app]") {
    const Standing holds{.still = Still::holds};
    const Standing changed{
        .still = Still::changed,
        .files = {"notes-on-anna.txt", "src/a.cpp", "src/s3cret.cpp"},
        .committed = {"src/a.cpp", "src/s3cret.cpp"}}; // the notes are nobody's to read
    const std::vector<CheckList::Check> checks{
        {.command = "make lint", .exit = 0, .took = 1s, .standing = holds},
        {.command = "bin/check src", .exit = 1, .took = 2s, .standing = changed},
        {.command = "cd /home/me/x && make KEY=s3cret test", .exit = 0, .took = 3s},
        {.command = "ls /srv/anna && make test", .exit = 0},
        {.command = "/home/you/bin/check-it test", .exit = 0}};
    const std::vector<std::string> gates{"bin/check"};
    const auto scrub = [](std::string_view text) {
        std::string out{text};
        if (const auto at = out.find("s3cret"); at != std::string::npos) {
            out.replace(at, 6, "[redacted]");
        }
        return out;
    };
    const auto rows = receipts(checks, gates, "/home/me", scrub);
    REQUIRE(rows.size() == 5);
    CHECK(rows[0].command == "bin/check src");
    CHECK(rows[0].still == Still::changed);
    CHECK(rows[0].files == "src/a.cpp, src/[redacted].cpp");
    CHECK(rows[0].exit == 1);
    CHECK(rows[1].command == "~/bin/check-it test"); // another user's home
    CHECK(rows[2].command == "ls /srv/anna && make test");
    CHECK(rows[3].command == "cd ~/x && make KEY=[redacted] test");
    CHECK(rows[3].took == 3s);
    CHECK(rows[4].command == "make lint");
    CHECK(receipts({}, gates, "/home/me", scrub).empty());
}

TEST_CASE("app checks: the judge gets each call by its whole line, with the worst of its checks",
          "[app]") {
    using Tree = agent::CheckFact::Tree;
    const std::vector<CheckList::Check> checks{
        {.command = "make lint", .line = "make lint", .standing = {.still = Still::holds}},
        {.command = "make a",
         .line = "make a; make b",
         .standing = {.still = Still::unknown, .why = "w"}},
        {.command = "make b",
         .line = "make a; make b",
         .standing = {.still = Still::changed, .files = {"a", "b", "c", "d"}}},
        {.command = "make c",
         .line = "x && make c",
         .standing = {.still = Still::unknown, .files = {"a"}}}};
    const auto facts = for_judge(checks);
    REQUIRE(facts.size() == 3);
    CHECK(facts[0].command == "make lint");
    CHECK(facts[0].tree == Tree::same);
    CHECK(facts[1].command == "make a; make b");
    CHECK(facts[1].tree == Tree::changed);
    CHECK(facts[1].detail == "a, b, c and 1 more");
    CHECK(facts[2].tree == Tree::unknown);
    CHECK(facts[2].detail == "a changed meanwhile");
}
