#include "lol/app/check_list.hpp"
#include "lol/app/run_facts.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;

namespace {

struct Rig {
    std::chrono::steady_clock::time_point now{};
    RunFacts facts{"/repo", [this] { return now; }};
    int next = 0;

    provider::ToolCall call(std::string name, boost::json::object args) {
        provider::ToolCall call;
        call.id = std::to_string(++next);
        call.name = std::move(name);
        call.args = std::move(args);
        return call;
    }

    provider::ToolCall start(std::string name, boost::json::object args) {
        auto started = call(std::move(name), std::move(args));
        facts.on_tool("main", started);
        return started;
    }

    void end(const provider::ToolCall& call, std::string text = "exit=0 (3 ms)") {
        facts.on_tool_result("main", {.call_id = call.id, .content = std::move(text)});
    }

    void bash(std::string_view command) { end(start("bash", {{"command", command}})); }

    void write(std::string_view path) {
        end(start("write", {{"path", path}, {"content", "a"}}), "wrote 1 lines");
    }

    // `make test` and, when a file changed since, ` old`.
    [[nodiscard]] std::vector<std::string> checks() const {
        std::vector<std::string> out;
        for (const auto& c : facts.checks()) {
            out.push_back(c.command + (c.stale ? " old" : ""));
        }
        return out;
    }
};

using Names = std::vector<std::string>;

} // namespace

TEST_CASE("app checks: a check is old once a file changed after it started", "[app]") {
    Rig r;
    r.bash("make test");
    CHECK(r.checks() == Names{"make test"});
    r.write("/tmp/lol-1/scratchpad/7/try.py"); // the agent's own note
    CHECK(r.checks() == Names{"make test"});
    const auto running = r.start("bash", {{"command", "make build"}});
    r.write("src/a.cpp"); // another call of the same reply, while it runs
    r.now += 90s;
    r.end(running);
    CHECK(r.checks() == Names{"make test old", "make build old"});
    CHECK(r.facts.checks().back().took == 90s);
    r.bash("make test");
    CHECK(r.checks() == Names{"make build old", "make test"});
    r.facts.begin({}); // the next run tells of its own
    CHECK(r.checks().empty());
}

TEST_CASE("app checks: the result of the newer files stands, whichever check ends last", "[app]") {
    Rig r;
    const auto slow = r.start("bash", {{"command", "make test"}});
    r.write("src/a.cpp");
    r.end(r.start("bash", {{"command", "make test"}}), "exit=2 (3 ms)");
    r.end(slow);
    REQUIRE(r.checks() == Names{"make test"});
    CHECK(r.facts.checks().front().exit == 2);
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
    CHECK(r.facts.checks().front().exit == 0);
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
    CHECK(r.facts.checks().front().exit == 2);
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

TEST_CASE("app checks: git and sed change files too, before or after the check on their line",
          "[app]") {
    for (const auto* const line : {"git merge origin/main",
                                   "git pull --rebase",
                                   "git checkout main",
                                   "git reset --hard HEAD~1",
                                   "git restore src/a.cpp",
                                   "git restore --staged --worktree src/a.cpp",
                                   "git rm -q src/a.cpp",
                                   "git mv src/a.cpp src/b.cpp",
                                   "sed -i 's/a/b/' src/a.cpp",
                                   "sed --in-place=.bak 's/a/b/' src/a.cpp",
                                   "git switch -c fix origin/main",
                                   "git checkout -b fix v1",
                                   "patch -p1 < fix.diff"}) {
        CAPTURE(line);
        Rig r;
        r.bash("make test");
        r.bash(line);
        CHECK(r.checks() == Names{"make test old"});
        r.bash(std::string{line} + " && make test");
        CHECK(r.checks() == Names{"make test"});
        r.bash("make test && " + std::string{line});
        CHECK(r.checks() == Names{"make test old"});
    }
    for (const auto* const line : {"git checkout -b feat/x",
                                   "git switch -c feat/x",
                                   "git commit -am x",
                                   "git push",
                                   "git restore --staged a",
                                   "git reset HEAD~1",
                                   "sed 's/a/b/' a"}) {
        CAPTURE(line);
        Rig r;
        r.bash("make test");
        r.bash(line);
        CHECK(r.checks() == Names{"make test"});
    }
}

TEST_CASE("app checks: each checkout has its own results, and its own changes", "[app]") {
    Rig r;
    r.facts.on_agent(
        "worker:x", "worker", lol::agent::AgentPhase::start, "m", {".claude/worktrees/x/src/**"});
    const auto worker = [&r](std::string_view command, std::string text) {
        r.now += 1s;
        const auto call = r.call("bash", {{"command", command}});
        r.facts.on_tool("worker:x", call);
        r.facts.on_tool_result("worker:x", {.call_id = call.id, .content = std::move(text)});
    };
    r.end(r.start("bash", {{"command", "make test"}}), "exit=2 (3 ms)");
    worker("make test", "exit=0 (3 ms)"); // proves nothing of main's files
    CHECK(r.checks() == Names{"make test", "cd .claude/worktrees/x && make test"});
    CHECK(r.facts.checks().front().exit == 2);

    worker("git pull", "exit=0 (3 ms)"); // changes its own files alone
    CHECK(r.checks() == Names{"make test", "cd .claude/worktrees/x && make test old"});
    r.now += 1s;
    r.bash("cd .claude/worktrees/x && make test"); // main's look at them is the same check
    CHECK(r.checks() == Names{"make test", "cd .claude/worktrees/x && make test"});
    r.write("/repo/.claude/worktrees/x/src/a.cpp");
    CHECK(r.checks() == Names{"make test", "cd .claude/worktrees/x && make test old"});
    r.write("src/a.cpp");
    CHECK(r.checks() == Names{"make test old", "cd .claude/worktrees/x && make test old"});

    // git changes the tree it works in, from wherever it is called.
    for (const auto* const line : {"git -C .claude/worktrees/x pull",
                                   "git -C .claude -C worktrees/x pull",
                                   "cd .claude && git -c a.b=c -C worktrees/x/src pull",
                                   "(cd .claude/worktrees/x && git pull)",
                                   "make test && git -C /repo/.claude/worktrees/x pull"}) {
        CAPTURE(line);
        r.now += 1s;
        r.bash("make test");
        r.bash("cd .claude/worktrees/x && make test");
        r.now += 1s;
        r.bash(line);
        const auto after = r.checks();
        CHECK(std::ranges::contains(after, "make test"));
        CHECK(std::ranges::contains(after, "cd .claude/worktrees/x && make test old"));
    }
    r.now += 1s;
    r.bash("cd .claude/worktrees/x && make test");
    r.bash("(cd .claude/worktrees/x && make lint) && git pull"); // the checkout's own files
    CHECK(r.checks() == Names{"make test old",
                              "cd .claude/worktrees/x && make test",
                              "cd .claude/worktrees/x && make lint"});
    r.now += 1s;
    r.bash("git pull && git -C .claude/worktrees/x pull && make test && "
           "cd .claude/worktrees/x && make test && make lint"); // each on what it brought
    CHECK(r.checks() == Names{"make test", "cd .claude/worktrees/x && make test && make lint"});

    // Each directory of a line that failed is the worker's: main's pass in its own `api` stands.
    r.now += 1s;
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
}

TEST_CASE("app checks: a receipt has the gate first, then the newest, and nothing private",
          "[app]") {
    const std::vector<CheckList::Check> checks{
        {.command = "make lint", .exit = 0, .took = 1s},
        {.command = "bin/check src", .exit = 1, .took = 2s, .stale = true},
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
    CHECK(rows[0].stale);
    CHECK(rows[0].exit == 1);
    CHECK(rows[1].command == "~/bin/check-it test"); // another user's home
    CHECK(rows[2].command == "ls /srv/anna && make test");
    CHECK(rows[3].command == "cd ~/x && make KEY=[redacted] test");
    CHECK(rows[3].took == 3s);
    CHECK(rows[4].command == "make lint");
    CHECK(receipts({}, gates, "/home/me", scrub).empty());
}
