// When a run turns from its plan to the build: from the tools' results and git alone.
#include "lol/app/plan_handover.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace lol;
namespace asio = boost::asio;

namespace {

class FakeGit final : public agent::Shell {
public:
    int exit = 1;
    std::vector<std::string> asked;

    asio::awaitable<std::expected<agent::ShellResult, std::string>>
    run(std::string command, std::filesystem::path /*cwd*/) override {
        asked.push_back(std::move(command));
        co_return agent::ShellResult{.exit_code = exit, .output = {}};
    }
};

struct Rig {
    FakeGit git;
    std::vector<std::string> told;
    app::RunFacts facts{"/repo"};
    app::PlanHandover plan{facts,
                           git,
                           "/repo",
                           [] { return std::string{"LIVE-WORK\n"}; },
                           [this](std::string line) { told.push_back(std::move(line)); }};
    int calls = 0;
    std::string who = "main";

    void tool(std::string_view name, boost::json::object args, std::string result) {
        provider::ToolCall call;
        call.id = std::to_string(++calls);
        call.name = std::string{name};
        call.args = std::move(args);
        facts.on_tool(who, call);
        facts.on_tool_result(who, {call.id, std::move(result), false});
    }

    void write(std::string path) {
        auto said = "wrote 3 lines to " + path;
        tool("write", {{"path", std::move(path)}}, std::move(said));
    }

    void pr(int number, bool merged) {
        tool("pr_write",
             {{"action", merged ? "merge" : "create"}},
             merged ? std::format("PR #{} merged: merge sha abc", number)
                    : std::format("created PR #{} https://example.com/pull/{}", number, number));
    }

    std::optional<std::string> due() {
        asio::io_context io;
        auto answer = asio::co_spawn(io, plan.due(), asio::use_future);
        io.run();
        return answer.get();
    }
};

constexpr auto kPlan = "docs/plans/2026/12/16/101-x/overview.md";

} // namespace

TEST_CASE("hand-over: when the plan's PR merges, once", "[app][plan]") {
    Rig r;
    CHECK_FALSE(r.due());
    r.write(kPlan);
    CHECK_FALSE(r.due());
    r.pr(12, false);
    CHECK_FALSE(r.due());
    r.pr(12, true);
    const auto brief = r.due().value_or("");
    CHECK(brief.contains("PR #12 merged"));
    CHECK(brief.contains("docs/plans/2026/12/16/101-x/. "));
    CHECK(brief.contains("default branch"));
    CHECK(brief.contains("LIVE-WORK"));
    CHECK_FALSE(r.due());
    CHECK(r.facts.landed_plan() == "docs/plans/2026/12/16/101-x"); // read, not used up
}

TEST_CASE("hand-over: without a PR, when git has the plan; asked only after a command",
          "[app][plan]") {
    Rig r;
    r.write(kPlan);
    (void)r.due(); // a run may go on from one that committed already
    const auto before = r.git.asked.size();
    CHECK_FALSE(r.due());
    CHECK(r.git.asked.size() == before);
    r.tool("bash", {{"command", "git commit -m plan"}}, "exit=0 (3 ms)");
    r.git.exit = 0;
    CHECK(r.due().has_value());
    CHECK(r.git.asked.back().contains("'docs/plans/2026/12/16/101-x'"));
}

TEST_CASE("hand-over: never once the build has started, or without a plan of its own",
          "[app][plan]") {
    Rig r;
    r.git.exit = 0;
    SECTION("code changed before the plan landed") {
        r.write(kPlan);
        r.write("src/main.cpp");
        r.pr(12, true);
        CHECK(r.facts.plan().built);
    }
    SECTION("an existing plan's status.yml is edited") {
        r.tool("edit", {{"path", "docs/plans/2026/12/16/101-x/status.yml"}}, "ok: 1 edits, +1 −1");
    }
    SECTION("the list of plans") {
        r.write("docs/plans/README.md");
    }
    SECTION("another PR merged, the plan's is open") {
        r.git.exit = 1;
        r.pr(3, false);
        r.write(kPlan);
        r.pr(12, false);
        r.pr(3, true);
    }
    SECTION("/planx and /feature") {
        r.facts.begin({.handed_over = true});
        r.write(kPlan);
        r.pr(12, false);
        r.pr(12, true);
    }
    CHECK_FALSE(r.due());
}

TEST_CASE("hand-over: a subagent writes the plan in a worktree; other docs and scratch files are "
          "not the build",
          "[app][plan]") {
    Rig r;
    r.who = "plan:1";
    r.write("/repo/.claude/worktrees/plan/docs/plans/2026/101-x/slices/01.md");
    r.write("/repo/.claude/worktrees/plan/docs/plans/2026/101-x/overview.md");
    r.write("docs/README.md");
    r.write("tmp/lol/body.txt");
    r.who = "main"; // only merges
    CHECK(r.facts.plan().dir == "docs/plans/2026/101-x");
    r.pr(12, false);
    CHECK_FALSE(r.facts.landed_plan());
    r.pr(12, true);
    CHECK(r.due().has_value());
    CHECK_FALSE(r.due());
}

TEST_CASE("hand-over: a call that an Esc cut off says nothing in the next run", "[app][plan]") {
    Rig r;
    provider::ToolCall call;
    call.id = "c";
    call.name = "write";
    call.args = {{"path", kPlan}};
    r.facts.on_tool("main", call);
    r.facts.begin({});
    r.facts.on_tool_result("main", {"c", "wrote 3 lines to it", false});
    CHECK(r.facts.plan() == app::PlanProgress{});
}

TEST_CASE("hand-over: goes on from where a stored run was", "[app][plan]") {
    Rig first;
    first.write(kPlan);
    first.pr(12, false);
    Rig later;
    later.facts.begin(first.facts.plan());
    CHECK_FALSE(later.due());
    later.pr(12, true);
    CHECK(later.due().has_value());
    Rig again;
    again.facts.begin(later.facts.plan());
    CHECK_FALSE(again.due());
}

TEST_CASE("hand-over: one line says how it went", "[app][plan]") {
    Rig r;
    r.plan.done(82'000, 9'000);
    r.plan.done(82'000, std::unexpected(agent::Failure{.message = "upstream down"}));
    REQUIRE(r.told.size() == 2);
    CHECK(r.told[0] == "the plan has landed: compacted 82k to 9k tokens before the build");
    CHECK(r.told[1].contains("could not compact"));
}
