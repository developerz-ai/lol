#include "lol/app/check_list.hpp"
#include "lol/app/run_facts.hpp"
#include "lol/ui/report.hpp"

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
#include <format>
#include <functional>
#include <future>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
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

TEST_CASE("app checks: a check that was red as the run found it is not the run's to answer for",
          "[app]") {
    Rig r;
    r.trees->put("notes.txt", "the user's, not committed");
    const auto broken = [&r] {
        r.facts->look({});
        return for_judge(r.facts->checks()).at(0).broken == Names{"make test"};
    };
    const auto check = [&r](bool green) {
        r.end(r.start("bash", {{"command", "make test"}}),
              green ? "exit=0 (3 ms)" : "exit=2 (3 ms)");
    };
    const auto begin = [&r](bool known) {
        r.facts->begin({});
        guards::UserWork theirs{.root = "/repo", .files = {{.path = "notes.txt"}}};
        theirs.incomplete = known ? "" : "git was too slow";
        // The commit the run began on: the files without the user's own change.
        const auto user_has = std::exchange(r.trees->disk["/repo"], {});
        const auto commit = r.trees->read("/repo", {}).value_or(TreePrint{}).tree;
        r.trees->disk["/repo"] = user_has;
        r.facts->began_on(commit, std::make_shared<const guards::UserWork>(std::move(theirs)));
    };
    begin(true);
    check(false);
    CHECK_FALSE(broken());
    r.bash("sed -i s/a/b/ src/a.cpp", {"src/a.cpp"});
    check(false);
    CHECK_FALSE(broken()); // still red, as it was
    check(true);
    check(false);
    CHECK(broken()); // the run had it green
    r.trees->put("src/a.cpp", "");

    begin(true);
    check(true);
    r.bash("sed -i s/a/b/ src/a.cpp", {"src/a.cpp"});
    check(false);
    CHECK(broken());
    begin(true); // a file that the run changed: the check never ran before
    check(false);
    CHECK(broken());
    // What nobody can tell is not held against the run.
    begin(false);
    check(false);
    CHECK_FALSE(broken());
    begin(true);
    r.trees->fails = "git is not installed";
    check(false);
    CHECK_FALSE(broken());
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
    const auto began = r.start("bash", {{"command", "make test"}});
    r.end(began, said);
    CHECK(r.checks().empty()); // nobody knows its end yet
    r.now += 90s;
    SECTION("alone") {
        r.trees->put("src/a.cpp", "a snapshot");
        r.facts->task_ended("bg_1", "exit=2 (90 s)", {});
        CHECK(r.checks() == Names{"make test"});
        CHECK(r.facts->checks().front().exit == 2);
        CHECK(r.facts->checks().front().took == 90s);
        CHECK(r.facts->checks().front().call == agent::CallRef{.agent = "main", .id = began.id});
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
        CHECK(told.unknown[0].ends_with("(result hidden: || true)"));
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
    // One that the run broke is not forgotten for another of the line, whichever comes first.
    const auto red = [](std::string command, Still still, bool broken) {
        return CheckList::Check{
            .command = command,
            .whole = command,
            .line = "make a; make b",
            .exit = 2,
            .standing = {.still = still, .files = {"a"}, .broken_here = broken}};
    };
    const std::vector<CheckList::Check> broken_first{red("make a", Still::changed, true),
                                                     red("make b", Still::changed, false)};
    CHECK(for_judge(broken_first).at(0).broken == Names{"make a"});
    const std::vector<CheckList::Check> broken_last{red("make a", Still::unknown, false),
                                                    red("make b", Still::changed, true)};
    CHECK(for_judge(broken_last).at(0).broken == Names{"make b"});
    const std::vector<CheckList::Check> neither{red("make a", Still::changed, false),
                                                red("make b", Still::unknown, false)};
    CHECK(for_judge(neither).at(0).broken.empty());
}

TEST_CASE("app checks: the judge learns in which checkout a call ran, when it was one", "[app]") {
    const auto in = [](std::string top) {
        CheckList::Look look;
        look.after = TreePrint{.top = std::move(top), .tree = "t"};
        return look;
    };
    const auto top = [](std::vector<CheckList::Look> looks) {
        CheckList::Ran ran;
        ran.looks = std::move(looks);
        const std::vector<Told<CheckList::Since>> since(ran.looks.size(), CheckList::Since{});
        return standing_of({}, ran, since).top;
    };
    CHECK(top({in("/shop"), in("/shop")}) == "/shop");
    CHECK(top({in("/shop"), in("/other")}).empty());
    CHECK(top({}).empty());
    const auto line = [](std::string first, std::string second, std::string second_call = "c1") {
        const std::vector<CheckList::Check> checks{
            {.command = "make a",
             .line = "make a; make b",
             .standing = {.top = std::move(first)},
             .call = {.agent = "main", .id = "c1"}},
            {.command = "make b",
             .line = "make a; make b",
             .standing = {.top = std::move(second)},
             .call = {.agent = "main", .id = std::move(second_call)}}};
        Names tops;
        for (const auto& fact : for_judge(checks)) {
            tops.push_back(fact.top.string());
        }
        return tops;
    };
    CHECK(line("/shop", "/shop") == Names{"/shop"}); // two checks of one call
    CHECK(line("/shop", "/other") == Names{""});
    CHECK(line("/shop", "/other", "c2") == Names{"/shop", "/other"}); // two runs
}

TEST_CASE("app checks: the judge gets a run of a line for each worktree it ran in", "[app]") {
    // Failure first: one fact for both, the files of the one and the call of the other.
    using Tree = agent::CheckFact::Tree;
    Rig r;
    std::vector<agent::CallRef> calls;
    for (const std::string name : {"a", "b"}) {
        const auto home = "/repo/.claude/worktrees/" + name;
        r.trees->disk[home];
        r.facts->on_agent("worker:" + name,
                          "worker",
                          agent::AgentPhase::start,
                          "m",
                          {".claude/worktrees/" + name});
        const auto call =
            r.FactsRig::start("worker:" + name, "bash", {{"command", "make test"}}, home);
        r.FactsRig::end("worker:" + name, call, name == "a" ? "exit=2 (3 ms)" : "exit=0 (3 ms)");
        calls.push_back({.agent = "worker:" + name, .id = call.id});
    }
    r.trees->put("/repo/.claude/worktrees/a/src/a.cpp", "other");
    r.facts->look({});
    const auto facts = for_judge(r.facts->checks());
    REQUIRE(facts.size() == 2);
    CHECK(facts[0].call == calls[0]);
    CHECK(facts[0].tree == Tree::changed);
    CHECK(facts[0].detail == "src/a.cpp");
    CHECK(facts[0].top == "/repo/.claude/worktrees/a");
    CHECK(facts[1].call == calls[1]);
    CHECK(facts[1].tree == Tree::same);
    CHECK(facts[1].top == "/repo/.claude/worktrees/b");
}

TEST_CASE("app checks: a line that stopped early the second time is two runs for the judge",
          "[app]") {
    // Its `make b` still stands from the first call, on the files of that one.
    using Tree = agent::CheckFact::Tree;
    Rig r;
    const auto run = [&r](std::string_view codes) {
        const auto call = r.start("bash", {{"command", "make a && make b"}});
        r.end(call, std::format("exit=2 (3 ms)\n[exit codes: {}]", codes));
        return agent::CallRef{.agent = "main", .id = call.id};
    };
    const auto first = run("make 0 && make 2");
    r.write("src/a.cpp");
    const auto second = run("make 2 && make -");
    r.facts->look({});
    const auto facts = for_judge(r.facts->checks());
    REQUIRE(facts.size() == 2);
    CHECK(facts[0].call == first);
    CHECK(facts[0].tree == Tree::changed);
    CHECK(facts[1].call == second);
    CHECK(facts[1].tree == Tree::same);
    CHECK(std::ranges::all_of(facts,
                              [](const auto& fact) { return fact.command == "make a && make b"; }));
}

TEST_CASE("app checks: the judge learns which call a check is of, and that is the newest",
          "[app]") {
    Rig r;
    const auto check = [&r](std::string_view result) {
        const auto call = r.start("bash", {{"command", "make test"}});
        r.end(call, std::string(result));
        return call.id;
    };
    const auto of = [&r] {
        r.facts->look({});
        return for_judge(r.facts->checks()).at(0);
    };
    const auto first = check("exit=0 (3 ms)");
    CHECK(of().call == agent::CallRef{.agent = "main", .id = first});
    CHECK(of().top == "/repo");
    const auto second = check("exit=2 (3 ms)");
    REQUIRE(first != second);
    CHECK(of().call == agent::CallRef{.agent = "main", .id = second});
}

namespace {

// The row of a check whose line hid its end.
std::string hidden_row(std::string command, std::string hidden_by) {
    const std::vector<PastCheck> hidden{
        {.command = std::move(command), .exit = -1, .hidden_by = std::move(hidden_by)}};
    const auto rows = rows_of({}, hidden, {});
    return rows.unknown.empty() ? std::string{} : rows.unknown.front();
}

} // namespace

TEST_CASE("app checks: the end of a stopped run reads in two seconds", "[app]") {
    // What a run left behind that an Esc stopped inside its gate, and Ctrl-C after it went on.
    Rig r;
    r.end(r.start("bash", {{"command", "bin/check-public-tree"}}));
    r.bash("ninja -C build/debug -j1 CMakeFiles/lol_core.dir/src/lol/ui/status.cpp.o "
           "CMakeFiles/lol_core.dir/src/lol/ui/panel.cpp.o; which clang-format");
    r.end(r.start("bash", {{"command", "bun test --max-concurrency 1 scripts/lib/guide.test.ts"}}),
          "exit=1 (3 ms)");
    r.bash("build/debug/lol_tests 'ui status:*'");
    r.end(r.start("bash", {{"command", "build/debug/lol_tests 'ui status: the live spinner*'"}}),
          "exit=2 (3 ms)");
    r.start("bash", {{"command", "heavy bin/check"}});
    r.now += 3min + 16s;
    r.facts->begin({}, {}, r.facts->so_far({})); // the next line went on with it
    const auto rows = r.facts->check_rows();
    CHECK(rows.verified.empty());
    CHECK(rows.failed.empty());
    const lol::ui::Report report{.outcome = "stopped", .elapsed = 9min, .unknown = rows.unknown};
    const std::string cut =
        "unknown   ninja -C build/debug -j1 CMakeFiles/lol_core.dir/src/lol/ui/status.cpp.o …";
    Names wide{cut + " (result hidden: ; which clang-format)",
               "          not known whether they still hold, the run was stopped after them:",
               "            bun test --max-concurrency 1 scripts/lib/guide.test.ts (exit 1)",
               "            build/debug/lol_tests 'ui status: the live spinner*' (exit 2)",
               "            build/debug/lol_tests 'ui status:*' (exit 0)",
               "          heavy bin/check (stopped after 3m)",
               "          and 1 earlier check",
               "stopped · 9m · 0 tok"};
    CHECK(lol::ui::render_report(report, 180, {}) == wide);
    wide.front() = cut + " (result hidden:";
    wide.insert(wide.begin() + 1, "            ; which clang-format)");
    CHECK(lol::ui::render_report(report, 100, {}) == wide);
    CHECK(lol::ui::render_report(report, 60, {}) ==
          Names{"unknown   ninja -C build/debug -j1",
                "            CMakeFiles/lol_core.dir/src/lol/ui/status.cpp.o",
                "            … (result hidden: ; which clang-format)",
                "          not known whether they still hold, the run was",
                "          stopped after them:",
                "            bun test --max-concurrency 1",
                "              scripts/lib/guide.test.ts (exit 1)",
                "            build/debug/lol_tests 'ui status: the live",
                "              spinner*' (exit 2)",
                "            build/debug/lol_tests 'ui status:*' (exit 0)",
                "          heavy bin/check (stopped after 3m)",
                "          and 1 earlier check",
                "stopped · 9m · 0 tok"});
}

TEST_CASE("app checks: of many that nobody can tell the red ones are never the ones dropped",
          "[app]") {
    std::vector<PastCheck> earlier{{.command = "make lint", .exit = 2}};
    for (int i = 0; i < 6; ++i) {
        earlier.push_back({.command = "make part" + std::to_string(i)});
    }
    const std::string head = "not known whether they still hold, the run was stopped after them:";
    CHECK(rows_of({}, {}, earlier).unknown ==
          Names{head + "\n  make lint (exit 2)\n  make part2 (exit 0)\n  make part3 (exit 0)"
                       "\n  make part4 (exit 0)\n  make part5 (exit 0)",
                "and 2 earlier checks"});
    // More red ones than the report shows of the others: each is named, no green one is.
    std::string reds = head;
    for (auto& check : earlier) {
        check.exit = check.command == "make part5" ? 0 : 1;
        reds += check.exit == 0 ? "" : "\n  " + check.command + " (exit 1)";
    }
    CHECK(rows_of({}, {}, earlier).unknown == Names{reds, "and 1 earlier check"});
    // One alone says it on its row, and never as if it held.
    CHECK(rows_of({}, {}, std::span{earlier}.first(1)).unknown ==
          Names{"make lint (exit 1), not known whether it still holds: the run was stopped after "
                "it"});
}

TEST_CASE("app checks: one that may be red outlasts those that were green", "[app]") {
    std::vector<PastCheck> earlier{
        {.command = "make e2e", .exit = -1, .hidden_by = "make e2e || true"}};
    for (int i = 0; i < 6; ++i) {
        earlier.push_back({.command = "make part" + std::to_string(i)});
    }
    const auto rows = rows_of({}, {}, earlier).unknown;
    REQUIRE(rows.size() == 3);
    CHECK(rows.front() == "make e2e (result hidden: || true)");
    CHECK(rows.back() == "and 2 earlier checks");
}

TEST_CASE("app checks: checks with one reason are told under it, whatever the reason", "[app]") {
    const Standing old{.still = Still::changed, .files = {"src/a.cpp"}};
    const Standing blind{.why = "git is not installed"};
    const std::vector<CheckList::Check> checks{
        {.command = "make lint", .whole = "make lint", .exit = 2, .suite = true, .standing = old},
        {.command = "make a", .whole = "make a", .standing = blind},
        {.command = "make docs", .whole = "make docs", .exit = 1, .suite = true, .standing = old},
        {.command = "make b", .whole = "make b", .exit = 3, .standing = blind}};
    const std::vector<PastCheck> hidden{
        {.command = "make x", .exit = -1, .hidden_by = "make x | tail -1"},
        {.command = "make y", .exit = -1, .hidden_by = "make y || true"},
        {.command = "make z", .exit = -1, .hidden_by = "make z 2>&1 | tail -1"}};
    CHECK(rows_of(checks, {}, {}).unknown ==
          Names{"before the last change (src/a.cpp):\n  make lint (exit 2)\n  make docs (exit 1)",
                "not known whether they still hold, git is not installed:\n  make b (exit 3)\n  "
                "make a (exit 0)"});
    CHECK(rows_of({}, hidden, {}).unknown ==
          Names{"make y (result hidden: || true)",
                "result hidden by | tail -1:\n  make x\n  make z"});
}

TEST_CASE("app checks: a hidden result says what hid it, not the check again", "[app]") {
    CHECK(hidden_row("make test", "make test || true") == "make test (result hidden: || true)");
    CHECK(hidden_row("cd app && make test", "make test; true") ==
          "cd app && make test (result hidden: ; true)");
    CHECK(hidden_row("make test", "make test 2>&1 | tee 'a; b'") ==
          "make test (result hidden: | tee 'a; b')");
    CHECK(hidden_row("make a && make b", "make a && make b || true") ==
          "make a && make b (result hidden: || true)");
    // Cut inside a quote, which nothing closes then.
    CHECK(hidden_row("make test ARGS='a very long list of arguments that goes on and on and on'",
                     "make test ARGS='a very long list of arguments that goes on a… || true")
              .ends_with(" (result hidden: || true)"));
    // What stands before it, or in the script it runs, is no part of it: all of that is news.
    CHECK(hidden_row("make test", "exit 0; make test") ==
          "make test (result hidden: exit 0; make test)");
    CHECK(hidden_row("./ci.sh", "make test || true") ==
          "./ci.sh (result hidden: make test || true)");
}

TEST_CASE("app checks: a name that is cut says so, at a word when it can", "[app]") {
    const auto named_so = [](const std::string& command) {
        Rig r;
        r.bash(command);
        r.facts->look({});
        const auto told = r.facts->checks().front();
        CHECK(told.command == command.substr(0, 80)); // what names are compared by
        const auto row = r.facts->check_rows().verified.front();
        // The same of a check of which only the name was kept.
        const std::vector<PastCheck> past{{.command = told.command}};
        CHECK(rows_of({}, {}, past).unknown.front().starts_with(row + " (exit 0)"));
        return row;
    };
    CHECK(named_so("make test") == "make test");
    CHECK(named_so("make -C services/billing/adapters/internal/payments/providers/european lint "
                   "STRICT=1") ==
          "make -C services/billing/adapters/internal/payments/providers/european lint …");
    CHECK(named_so("make " + std::string(90, 'x')) == "make " + std::string(71, 'x') + "…");
}

TEST_CASE("app checks: a check is named by its program, wherever that lies", "[app]") {
    // 25 of 61 rows of `verified` ended inside the path of a Python.
    const auto row = [](std::string_view line, std::string_view said = "exit=0 (3 ms)") {
        Rig r;
        r.end(r.start("bash", {{"command", line}}), std::string{said});
        r.facts->look({});
        const auto rows = r.facts->check_rows();
        return rows.verified.empty() ? rows.unknown.front() : rows.verified.front();
    };
    const std::string env = "/srv/scratch/e93a4c11-2b6f-4d5e-8f1a-0c9d7b6a5e43/venv";
    CHECK(row(env + "/bin/python -m pytest tests/ -q") == "python -m pytest tests/ -q");
    CHECK(row("cd app && PYTHONPATH=" + env + "/lib CI=1 timeout 60 ~/.local/bin/pytest 2>&1") ==
          "cd app && CI=1 timeout 60 pytest");
    CHECK(row("\"$VENV/bin/python\" -m pytest") == "\"python\" -m pytest");
    CHECK(row("$VENV/bin/python -m pytest") == "python -m pytest");
    CHECK(row("./bin/check src") == "./bin/check src"); // of the repository
    CHECK(row(env + "/bin/python -m pytest | tail -5") ==
          "python -m pytest (result hidden: | tail -5)");
}

TEST_CASE("app checks: a runner that is not installed is no red check", "[app]") {
    Rig r;
    const std::string said = "exit=1 (3 ms)\n/usr/bin/python3: No module named pytest";
    r.end(r.start("bash", {{"command", "python3 -m pytest"}}), said);
    r.facts->look({});
    CHECK(r.facts->check_rows().failed.empty());
    CHECK(r.facts->check_rows().unknown == Names{"python3 -m pytest did not run (exit 1)"});
    r.bash("python3 -m unittest");
    r.facts->look({});
    CHECK(r.facts->check_rows().unknown.empty());
    CHECK(r.facts->check_rows().verified == Names{"python3 -m unittest"});
}

TEST_CASE("app checks: a check the stop cut off is told once, until it has run again", "[app]") {
    Rig r;
    r.start("bash", {{"command", "cd app && make test > log 2>&1"}});
    r.now += 47s;
    CHECK(r.facts->check_rows().unknown == Names{"cd app && make test (stopped after 47s)"});
    CHECK(r.facts->checks().empty()); // for the judge and a PR it has not run
    const auto left = r.facts->so_far({});
    r.now += 1h; // nobody at the keyboard
    r.facts->begin({}, {}, left);
    CHECK(r.facts->check_rows().unknown == Names{"cd app && make test (stopped after 47s)"});
    SECTION("it ran again") {
        r.bash("cd app && make test");
        r.facts->look({});
        CHECK(r.facts->check_rows().unknown.empty());
        CHECK(r.facts->check_rows().verified == Names{"cd app && make test"});
    }
    SECTION("lol was killed: how long it ran, or whether it ended, was not kept") {
        auto killed = left;
        killed.killed = true;
        r.facts->begin({}, {}, killed);
        CHECK(r.facts->check_rows().unknown.empty());
    }
    SECTION("another run knows nothing of it") {
        r.facts->begin({});
        CHECK(r.facts->check_rows().unknown.empty());
    }
}

TEST_CASE("app checks: of several checks on a line the stop cut off, each is gone once it ran",
          "[app]") {
    Rig r;
    r.start("bash", {{"command", "make lint; make test"}});
    r.now += 47s;
    const auto left = r.facts->so_far({});
    r.facts->begin({}, {}, left);
    r.bash("make lint");
    r.facts->look({});
    CHECK(r.facts->check_rows().unknown == Names{"make test (stopped after 47s)"});
    r.bash("make test");
    r.facts->look({});
    CHECK(r.facts->check_rows().unknown.empty());
}

TEST_CASE("app checks: a red check is not forgotten for its next run, which the stop cut off",
          "[app]") {
    const auto after = [](std::string ended) {
        Rig r;
        r.end(r.start("bash", {{"command", "make test"}}), std::move(ended));
        r.start("bash", {{"command", "make test"}});
        r.now += 2min;
        r.facts->begin({}, {}, r.facts->so_far({}));
        return r.facts->check_rows().unknown;
    };
    CHECK(after("exit=2 (3 ms)") ==
          Names{"make test (exit 2), not known whether it still holds: the run was stopped after "
                "it"});
    CHECK(after("exit=0 (3 ms)") == Names{"make test (stopped after 2m)"});
}

TEST_CASE("app checks: what lol does not know as a check is told when it ended the run red",
          "[app]") {
    // Failure first: a red `./accept` was nowhere in the report, whatever main said of it.
    const auto unknown_after = [](const std::vector<std::pair<std::string, std::string>>& lines) {
        Rig r;
        for (const auto& [line, result] : lines) {
            r.end(r.start("bash", {{"command", line}}), result);
        }
        r.facts->look({});
        const auto rows = r.facts->check_rows();
        CHECK(rows.failed.empty());
        return rows.unknown;
    };
    const std::string red = "exit=3 (3 ms)";
    const std::string green = "exit=0 (3 ms)";
    const Names told{"./accept (exit 3), which lol does not know as a check"};
    CHECK(unknown_after({{"./accept", red}}) == told);
    CHECK(unknown_after({{"./accept 2>&1", red}, {"git status", green}, {"grep x y", red}}) ==
          told);
    CHECK(unknown_after({{"make test", green}, {"./accept", red}}) == told);
    CHECK(unknown_after({{"cd web && ./gen && hurl api.hurl", red}}) ==
          Names{"cd web && ./gen && hurl api.hurl (exit 3), which lol does not know as a check"});
    // A later run of it, another program or a check has the last word.
    CHECK(unknown_after({{"./accept", red}, {"./accept", green}}).empty());
    CHECK(unknown_after({{"./accept", red}, {"./other", green}}).empty());
    CHECK(unknown_after({{"./accept", red}, {"make test", green}}).empty());
    CHECK(unknown_after({{"./accept; make test", green}}).empty());
    // What looks, moves or talks is no check, and a program that is not there did not run.
    for (const auto* line :
         {"grep -q x a", "git push", "curl -f localhost", "/bin/rm a", "cd no"}) {
        INFO(line);
        CHECK(unknown_after({{line, red}}).empty());
    }
    CHECK(unknown_after({{"./accept", "exit=127 (3 ms)"}}).empty());
    CHECK(unknown_after({{"./accept | tee log", green}}).empty());
    // Its output went somewhere: the bash tool's row has its end.
    CHECK(unknown_after({{"./accept | tail -1", green + "\n[exit codes of the pipe: 3 0]"}}) ==
          Names{"./accept | tail -1 (exit 3), which lol does not know as a check"});
    CHECK(
        unknown_after({{"./accept | tee log", green + "\n[exit codes of the pipe: 3 0]"}}).size() ==
        1);
    CHECK(unknown_after({{"./accept > out.txt; tail -3 out.txt",
                          green + "\n[exit codes: accept 3; tail 0]"}}) == told);
    CHECK(
        unknown_after({{"./accept | tail -1", green + "\n[exit codes of the pipe: 0 0]"}}).empty());
    CHECK(unknown_after({{"./accept | head -1", green + "\n[exit codes of the pipe: 141 0]"}})
              .empty()); // head had enough of it
    CHECK(unknown_after({{"for i in 1 2; do ./accept; done", red}}).empty());

    // Neither the judge nor a PR's page has it, and a run that goes on remembers it.
    Rig r;
    r.end(r.start("bash", {{"command", "./accept"}}), red);
    CHECK(r.facts->checks().empty());
    CHECK(r.facts->so_far({}).checks == std::vector<PastCheck>{{.command = "./accept", .exit = 3}});
}

TEST_CASE("app checks: a compaction pins how they stand, the red ones first", "[app]") {
    Rig r;
    r.bash("make build");
    r.end(r.start("bash", {{"command", "make check"}}), "exit=2 (3 ms)");
    r.end(r.start("bash", {{"command", "./accept"}}), "exit=3 (3 ms)");
    r.facts->look({});
    CHECK(as_pins(r.facts->check_rows()) ==
          Names{"red: make check (exit 2)",
                "not known: ./accept (exit 3), which lol does not know as a check",
                "green: make build"});
    CHECK(as_pins({}).empty());
}

TEST_CASE("app checks: a command that is no check is not told when the stop cuts it off", "[app]") {
    Rig r;
    r.start("bash", {{"command", "sleep 100"}});
    r.start("read", {{"path", "src/a.cpp"}});
    r.now += 3min;
    CHECK(r.facts->check_rows().unknown.empty());
    CHECK(r.facts->so_far({}).checks.empty());
    // Another agent works on beside it: main's stop is not its own.
    r.FactsRig::start("worker:1", "bash", {{"command", "make test"}});
    CHECK(r.facts->check_rows().unknown.empty());
}
