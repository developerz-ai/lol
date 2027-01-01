#include "lol/app/run_facts.hpp"
#include "lol/config/scratchpad.hpp"

#include "support/app_fakes.hpp"
#include "support/temp_dir.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using lol::app::RunFacts;

namespace {

provider::ToolCall call(std::string id, std::string name) {
    provider::ToolCall c;
    c.id = std::move(id);
    c.name = std::move(name);
    c.args = {{"path", "a"}};
    return c;
}

provider::ToolResult result(std::string id, bool error = false) {
    return {.call_id = std::move(id), .content = "r", .is_error = error};
}

// A background agent's report, as its mail carries it.
std::string report(std::string_view agent, std::string_view said) {
    return std::format("finished (nobody else at work):\nagent {} · 9 tok · 1s\n{}", agent, said);
}

} // namespace

TEST_CASE("run facts: a change that failed, is not over, or is not main's begins no work",
          "[app]") {
    RunFacts facts{"/repo"};
    facts.begin({});
    facts.on_tool("main", call("1", "edit"));
    CHECK_FALSE(facts.work_begun());
    facts.on_tool_result("main", result("1", true));
    facts.on_tool("main", call("2", "read"));
    facts.on_tool_result("main", result("2"));
    facts.on_tool("main", call("3", "edit"));
    facts.on_tool("explore:1", call("3", "edit")); // ids repeat between agents
    facts.on_tool_result("explore:1", result("3"));
    CHECK_FALSE(facts.work_begun());
}

TEST_CASE("run facts: one of several calls side by side is enough, until the next run", "[app]") {
    RunFacts facts{"/repo"};
    facts.begin({});
    facts.on_tool("main", call("1", "edit"));
    facts.on_tool("main", call("2", "write"));
    facts.on_tool_result("main", result("2", true));
    facts.on_tool_result("main", result("1"));
    CHECK(facts.work_begun());
    facts.on_tool("main", call("3", "read"));
    facts.on_tool_result("main", result("3"));
    CHECK(facts.work_begun());
    facts.begin({});
    CHECK_FALSE(facts.work_begun());
}

namespace {

provider::ToolCall with_args(std::string id, std::string name, boost::json::object args) {
    provider::ToolCall c;
    c.id = std::move(id);
    c.name = std::move(name);
    c.args = std::move(args);
    return c;
}

// The files a check runs on are there, and stay as they are.
void ran(RunFacts& facts,
         std::string_view agent,
         const provider::ToolCall& c,
         std::string content,
         bool error = false) {
    facts.on_tool(agent, c);
    facts.starts(std::string{agent}, c.id, "/repo", {});
    facts.ended(std::string{agent}, c.id, content, {});
    facts.on_tool_result(agent,
                         {.call_id = c.id, .content = std::move(content), .is_error = error});
}

} // namespace

TEST_CASE("run facts: a check stopped while it waited for a slot never ran, and that is said",
          "[app]") {
    using namespace std::chrono_literals;
    using Names = std::vector<std::string>;
    app::test::FactsRig r;
    (void)r.start("main", "bash", {{"command", "make test"}});
    r.now += 3s;
    r.facts->queued("main", "make test", true);
    const Names never{"make test (never began: it waited for a heavy slot)"};
    SECTION("it waits") {
        CHECK(r.facts->check_rows().unknown == never);
    }
    SECTION("the stop takes it out of the queue first") {
        r.now += 20s;
        r.facts->queued("main", "make test", true);
        CHECK(r.facts->check_rows().unknown == never);
    }
    SECTION("stopped as soon as it got its slot: it ran") {
        r.now += 20s;
        r.facts->queued("main", "make test", false);
        r.now += 500ms;
        CHECK(r.facts->check_rows().unknown == Names{"make test (stopped after 0s)"});
    }
    SECTION("it got its slot: the time it ran, not the time it waited") {
        r.now += 20s;
        r.facts->queued("main", "make test", false);
        r.now += 47s;
        CHECK(r.facts->check_rows().unknown == Names{"make test (stopped after 47s)"});
    }
}

TEST_CASE("run facts: the run's PRs are in its ledger, with gate, head, merge and review",
          "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.read_with(std::make_unique<app::test::FakeTrees>());
    facts.begin({});
    std::vector<int> merged;
    facts.ledger().set_on_merged([&](const agent::PrEntry& e) { merged.push_back(e.number); });
    ran(facts, "main", with_args("1", "bash", {{"command", "bin/check"}}), "exit=0 (3 s)\nok");
    ran(facts,
        "main",
        with_args("2", "pr_write", {{"action", "create"}, {"base", "main"}}),
        "created PR #12 https://github.com/o/r/pull/12\nnext: pr {action: \"wait\"}");
    ran(facts, "main", with_args("3", "pr_write", {{"action", "create"}}), "gh failed", true);
    ran(facts,
        "main",
        with_args("4", "pr", {{"pr", 12}}),
        "verdict: green — all passed\npr: #12 (OPEN) https://x/pull/12\nhead: "
        "abcdef0123456789abcdef0123456789abcdef01\nchecks: none registered\n");
    ran(facts,
        "main",
        with_args("5", "task", {{"role", "review"}, {"prompt", "Review PR #12 for bugs"}}),
        "agent review:1 · 900 tok · 2m\nTwo nits.\nFindings: 2\nOpen: 0");
    ran(facts,
        "main",
        with_args("6", "pr_write", {{"action", "merge"}, {"pr", 12}}),
        "PR #12 merged: merge sha 999 (head abcdef0123456789abcdef0123456789abcdef01 via "
        "squash); branch deleted\nhttps://x/pull/12");
    ran(facts,
        "main",
        with_args("7", "bash", {{"command", "gh pr create --fill"}}),
        "exit=0 (1 s)\nhttps://github.com/o/r/pull/13");
    const auto prs = facts.ledger().entries();
    REQUIRE(prs.size() == 2);
    const auto& pr = prs[0];
    CHECK(pr.number == 12);
    CHECK(pr.base == "main");
    CHECK(pr.state == "merged");
    CHECK(pr.ci == "green");
    CHECK(pr.gate_cmd == "bin/check");
    CHECK(pr.gate_exit == 0);
    CHECK(pr.head_sha == "abcdef0123456789abcdef0123456789abcdef01");
    CHECK_FALSE(pr.merged_at.empty());
    REQUIRE(pr.reviews.size() == 1);
    CHECK(pr.reviews[0].head_sha == pr.head_sha); // the head it had when the review started
    CHECK(pr.reviews[0].findings == 2);
    CHECK(pr.reviews[0].open == 0);
    CHECK(prs[1].number == 13);
    CHECK(prs[1].state == "open");
    CHECK(merged == std::vector<int>{12});
}

TEST_CASE("run facts: a background reviewer's mail is its review; a sha in the brief is its head",
          "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.begin({}, {{.number = 7, .head_sha = "1111111aaaa", .state = "open"}});
    facts.on_agent("review:2", "review", agent::AgentPhase::start, "z/glm", {});
    ran(facts,
        "main",
        with_args("1",
                  "task",
                  {{"role", "review"},
                   {"prompt", "Review PR 7 at 0aaaaaa (the old head)"},
                   {"background", true}}),
        "started agent review:2 in the background; its report arrives as mail.");
    facts.on_mail("someone", "main", "Findings: 0");
    CHECK(facts.ledger().entries()[0].reviews.empty());
    facts.on_mail("review:2", "main", "is src/a.cpp generated?"); // no review yet
    CHECK(facts.ledger().entries()[0].reviews.empty());
    facts.on_mail("review:2", "main", report("review:2", "All good. No findings."));
    const auto pr = facts.ledger().entries()[0];
    REQUIRE(pr.reviews.size() == 1);
    CHECK(pr.reviews[0].head_sha == "0aaaaaa");
    CHECK(pr.reviews[0].reviewer_model == "z/glm");
    CHECK(pr.reviews[0].open == 0);
}

TEST_CASE("run facts: looking at another run's PR does not make it this run's", "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.begin({});
    std::vector<int> merged;
    facts.ledger().set_on_merged([&](const agent::PrEntry& e) { merged.push_back(e.number); });
    ran(facts,
        "main",
        with_args("1", "pr", {{"pr", 40}}),
        "verdict: merged — landed\npr: #40 (MERGED) https://x/pull/40\nhead: "
        "abcdef0123456789abcdef0123456789abcdef01\n");
    CHECK(facts.ledger().entries().empty());
    CHECK(merged.empty());
}

TEST_CASE("run facts: another repo's PR is none of this ledger's", "[app][ledger]") {
    const lol::test::TempDir dir;
    const auto root = std::filesystem::canonical(dir.path()) / "repo";
    for (const auto* const repo : {".", "vendor", "app/third", ".claude/worktrees/x", "../other"}) {
        std::filesystem::create_directories(root / repo / ".git");
    }
    std::filesystem::create_directories(root / "third"); // of this one, app/third is not
    using Names = std::vector<std::string>;
    Names others;
    const auto known = [&root, &others](std::string_view line, std::string_view said) {
        RunFacts facts{root};
        facts.begin({}, {{.number = 7, .state = "open"}});
        ran(facts,
            "main",
            with_args("1", "bash", {{"command", line}}),
            std::format("exit=0 (1 s)\n{}", said));
        others.clear();
        for (const auto& pr : facts.other_prs()) {
            others.push_back(std::format("{}#{} {}", pr.repo, pr.number, pr.state));
        }
        const auto prs = facts.ledger().entries();
        return prs.size() == 1 ? prs.front().state : std::format("{} PRs", prs.size());
    };
    constexpr std::string_view kUrl = "https://github.com/team/other/pull/7";
    constexpr std::string_view kNine = "https://github.com/team/other/pull/9";
    for (const auto* const line : {"gh pr create --fill -R team/other",
                                   "GH_REPO=team/other gh pr create --fill",
                                   "cd ../other && gh pr create --fill",
                                   "cd vendor && gh pr create --fill", // a submodule
                                   "cd app && cd third && gh pr create --fill",
                                   "cd /elsewhere && gh pr create --fill",
                                   "cd \"$OTHER\" && gh pr create --fill",
                                   "cd && gh pr create --fill"}) {
        CAPTURE(line);
        CHECK(known(line, kNine) == "open"); // #9 is not in it
        CHECK(others == Names{"team/other#9 open"});
    }
    // One of each on a line: each is told of its own.
    CHECK(known("gh pr create --fill && cd ../other && gh pr create --fill",
                std::format("https://github.com/o/r/pull/8\n{}", kNine)) == "2 PRs");
    CHECK(others == Names{"team/other#9 open"});
    CHECK(known("gh pr view https://github.com/team/other/pull/7 --json number,state",
                R"({"number":7,"state":"MERGED"})") == "open");
    CHECK(known("cd ../other && gh pr view 7 --json state", R"({"state":"MERGED"})") == "open");

    // This repo's, wherever in it the line runs.
    for (const auto& line : {std::format("cd {} && gh pr create --fill", root.string()),
                             std::string{"cd app/ && gh pr create -t x -b https://o.example/notes"},
                             std::string{"cd app && cd ../third && gh pr create --fill"},
                             std::string{"cd .claude/worktrees/x && gh pr create --fill"}}) {
        CAPTURE(line);
        CHECK(known(line, "https://github.com/o/r/pull/9") == "2 PRs");
        CHECK(others.empty());
    }
    CHECK(known("git push -u origin x && gh pr create -t x -b https://o.example/1", kNine) ==
          "2 PRs");
    CHECK(known("cat pr-url.txt; gh pr create --fill || true", kUrl) == "open");
}

TEST_CASE("run facts: pr and pr_write with a dir are about that repo's PRs", "[app][ledger]") {
    // Failure first: #7 merged there was #7 merged here, and the plan's PR was landed.
    const lol::test::TempDir dir;
    const auto root = std::filesystem::canonical(dir.path()) / "repo";
    for (const auto* const repo : {".", ".claude/worktrees/x", "../other"}) {
        std::filesystem::create_directories(root / repo / ".git");
    }
    RunFacts facts{root};
    facts.begin({.dir = "docs/plans/x", .open_prs = {7}}, {{.number = 7, .state = "open"}});
    std::vector<int> merged;
    facts.ledger().set_on_merged([&](const agent::PrEntry& e) { merged.push_back(e.number); });
    const auto others = [&facts] {
        std::vector<std::string> out;
        for (const auto& pr : facts.other_prs()) {
            out.push_back(std::format("{}#{} {}", pr.repo, pr.number, pr.state));
        }
        return out;
    };
    using Names = std::vector<std::string>;
    const auto there = (root / "../other").lexically_normal().string();
    const auto status = [](std::string_view repo, std::string_view state) {
        return std::format("verdict: {0} — so\npr: #7 ({0}) https://github.com/{1}/pull/7\nhead: "
                           "abcdef0123456789abcdef0123456789abcdef01\n",
                           state,
                           repo);
    };

    // A look at one that is not this run's claims none of them.
    ran(facts,
        "main",
        with_args("1", "pr", {{"pr", 7}, {"dir", there}}),
        status("team/other", "MERGED"));
    CHECK(others().empty());
    ran(facts,
        "main",
        with_args("2", "pr_write", {{"action", "create"}, {"title", "t"}, {"dir", there}}),
        "created PR #7 https://github.com/team/other/pull/7\nnext: …");
    CHECK(others() == Names{"team/other#7 open"});
    ran(facts,
        "main",
        with_args("3", "pr_write", {{"action", "merge"}, {"pr", 7}, {"dir", there}}),
        "PR #7 merged: merge sha abc (head d1e2 via squash); branch deleted\n"
        "https://github.com/team/other/pull/7");
    CHECK(others() == Names{"team/other#7 merged"});
    CHECK(merged.empty());
    REQUIRE(facts.ledger().entries().size() == 1);
    CHECK(facts.ledger().entries()[0].state == "open");
    CHECK_FALSE(facts.plan().landed);

    // One that a merge queue there took is merged once a look says so.
    ran(facts,
        "main",
        with_args("4", "pr_write", {{"action", "create"}, {"title", "t"}, {"dir", there}}),
        "created PR #8 https://github.com/team/other/pull/8\nnext: …");
    ran(facts,
        "main",
        with_args("5", "pr", {{"pr", 8}, {"dir", there}}),
        "verdict: merged — landed\npr: #8 (MERGED) https://github.com/team/other/pull/8\nhead: "
        "a\n");
    CHECK(others() == Names{"team/other#7 merged", "team/other#8 merged"});

    // A worktree of this repo is this repo.
    ran(facts,
        "main",
        with_args(
            "6",
            "pr_write",
            {{"action", "merge"}, {"pr", 7}, {"dir", (root / ".claude/worktrees/x").string()}}),
        "PR #7 merged: merge sha abc (head d1e2 via squash); branch deleted\n"
        "https://github.com/o/r/pull/7");
    CHECK(merged == std::vector<int>{7});
    CHECK(others().size() == 2);
    CHECK(facts.plan().landed);
}

TEST_CASE("run facts: a PR opened by a command left in the background is told once it has ended",
          "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.begin({});
    ran(facts,
        "main",
        with_args(
            "1", "bash", {{"command", "make test && gh pr create --fill"}, {"background", true}}),
        "task bg_1 started (pgid 7); a reminder arrives when it exits");
    CHECK(facts.ledger().entries().empty());
    facts.task_ended("bg_1", "exit=0 (9 min)\nhttps://github.com/o/r/pull/7", {});
    REQUIRE(facts.ledger().entries().size() == 1);
    CHECK(facts.ledger().entries()[0].state == "open");
}

namespace {

// GitHub, as gh prints it: #7 is merged now.
class MergedSeven final : public agent::Shell {
public:
    boost::asio::awaitable<std::expected<agent::ShellResult, std::string>>
    run(std::string command, std::filesystem::path cwd) override {
        asked.push_back(cwd.string());
        CHECK(command.contains("gh api graphql"));
        co_return agent::ShellResult{
            .output = R"({"data":{"viewer":{"login":"me"},"repository":{"nameWithOwner":"o/r",)"
                      R"("p7":{"number":7,"state":"MERGED","headRefOid":"abc","mergedAt":)"
                      R"("2026-12-23T10:00:30Z"}}}})"};
    }

    std::vector<std::string> asked;
};

} // namespace

TEST_CASE("run facts: GitHub is asked once how an earlier lol's merge in the shell went",
          "[app][ledger]") {
    const auto facts = std::make_shared<RunFacts>("/repo");
    facts->begin({.dir = "docs/plans/x", .open_prs = {7}}, {{.number = 7, .state = "open"}});
    std::vector<int> merged;
    facts->ledger().set_on_merged([&](const agent::PrEntry& e) { merged.push_back(e.number); });
    MergedSeven github;
    const auto look = [&] {
        boost::asio::io_context io;
        auto done = boost::asio::co_spawn(
            io, app::look_at_prs(facts, github, "/repo"), boost::asio::use_future);
        io.run();
        done.get();
    };
    look();
    CHECK(github.asked.empty()); // there is nothing to ask
    facts->begin({.dir = "docs/plans/x", .open_prs = {7}},
                 {{.number = 7, .state = "asked to merge"}});
    look();
    CHECK(github.asked == std::vector<std::string>{"/repo"});
    CHECK(merged == std::vector<int>{7});
    CHECK(facts->plan().landed);
    look();
    CHECK(github.asked.size() == 1);

    // And about one that the user may have merged at the prompt, with a command of their own.
    facts->begin({.dir = "docs/plans/x", .open_prs = {7}}, {{.number = 7, .state = "open"}});
    facts->user_ran("git status");
    look();
    CHECK(github.asked.size() == 1);
    facts->user_ran("gh pr merge 7 --squash");
    look();
    CHECK(github.asked.size() == 2);
    CHECK(merged == std::vector<int>{7, 7});
    look();
    CHECK(github.asked.size() == 2);
}

TEST_CASE("run facts: a review is of the head it started on, not of a later push",
          "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.begin({}, {{.number = 7, .head_sha = "1111111aaaa", .state = "open"}});
    ran(facts,
        "main",
        with_args(
            "1", "task", {{"role", "review"}, {"prompt", "Review PR 7"}, {"background", true}}),
        "started agent review:3 in the background; its report arrives as mail.");
    facts.ledger().upsert({.number = 7, .head_sha = "2222222bbbb"}); // pushed meanwhile
    facts.on_mail("review:3", "main", report("review:3", "No findings."));
    const auto pr = facts.ledger().entries()[0];
    REQUIRE(pr.reviews.size() == 1);
    CHECK(pr.reviews[0].head_sha == "1111111aaaa");
}

TEST_CASE("run facts: the worktrees a run works in, until the next run", "[app]") {
    RunFacts facts{"/repo"};
    ran(facts,
        "main",
        with_args("1", "bash", {{"command", "git worktree add ../x -b x && make test"}}),
        "exit=2 (3 s)"); // the tests failed: the worktree is there
    ran(facts,
        "main",
        with_args(
            "2", "write", {{"path", "/repo/.claude/worktrees/y/src/a.cpp"}, {"content", "a"}}),
        "wrote 1 lines");
    ran(facts, "main", with_args("3", "read", {{"path", ".claude/worktrees/z/a"}}), "1 a");
    CHECK(facts.trees() == std::set<std::string>{"../x", ".claude/worktrees/y"});
    facts.begin({});
    CHECK(facts.trees().empty());
}

TEST_CASE("run facts: a review whose report says nothing countable is open", "[app][ledger]") {
    CHECK(lol::app::review_count("Looks fine to me.").open == 1);
    CHECK(lol::app::review_count("3 findings, open: 1").findings == 3);
    CHECK(lol::app::review_count("3 findings, open: 1").open == 1);
    CHECK(lol::app::review_count("Findings: none").open == 0);
    CHECK(lol::app::pr_named("look at pull/42 please") == 42);
    CHECK(lol::app::pr_named("no number") == 0);
}

TEST_CASE("run facts: a merge that an earlier lol asked for is one once GitHub says so",
          "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.begin({}, {{.number = 7, .state = "asked to merge"}});
    std::vector<int> merged;
    facts.ledger().set_on_merged([&](const agent::PrEntry& e) { merged.push_back(e.number); });
    const auto state = [&facts] { return facts.ledger().find(7).value_or(agent::PrEntry{}).state; };
    ran(facts,
        "main",
        with_args("2", "bash", {{"command", "gh pr view 7 --json state"}}),
        "exit=0 (1 s)\n{\"state\":\"MERGED\"}"); // a title can say that, too
    CHECK(state() == "asked to merge");
    CHECK(merged.empty());
    const auto look = [&facts](std::string_view shown) {
        ran(facts,
            "main",
            with_args("3", "pr", {{"pr", 7}}),
            std::format("verdict: x\npr: #7 ({}) https://x/pull/7\nhead: abc", shown));
    };
    look("OPEN"); // queued
    CHECK(state() == "open");
    look("MERGED");
    CHECK(state() == "merged");
    CHECK(merged == std::vector<int>{7});
}

TEST_CASE("run facts: a PR goes with no gate that is of older files", "[app][ledger]") {
    app::test::FactsRig r;
    const std::string x = "/repo/.claude/worktrees/x";
    r.trees->disk[x];
    r.facts->on_agent(
        "worker:x", "worker", agent::AgentPhase::start, "z/glm", {".claude/worktrees/x"});
    const auto bash =
        [&r](std::string_view agent, std::string_view command, const std::string& cwd) {
            r.end(agent, r.start(agent, "bash", {{"command", command}}, cwd), "exit=0 (3 s)");
        };
    const auto gate_of = [&r](std::string_view agent, int number, const std::string& cwd) {
        r.end(agent,
              r.start(agent, "bash", {{"command", "gh pr create --fill"}}, cwd),
              std::format("exit=0 (1 s)\nhttps://github.com/o/r/pull/{}", number));
        return r.facts->ledger().find(number).value_or(agent::PrEntry{}).gate_cmd;
    };
    bash("main", "bin/check", "/repo");
    bash("worker:x", "bin/check", x);
    r.trees->put("src/a.cpp", "a formatter's");
    CHECK(gate_of("main", 12, "/repo").empty());
    bash("worker:x", "git commit -qam x && git push", x);
    CHECK(gate_of("worker:x", 13, x) == "cd .claude/worktrees/x && bin/check"); // its own files
    // Opened on the gate's own line; and where the files cannot be read, none is known to differ.
    r.end("main",
          r.start("main", "bash", {{"command", "bin/check && git push && gh pr create --fill"}}),
          "exit=0 (1 s)\nhttps://github.com/o/r/pull/14");
    CHECK(r.facts->ledger().find(14).value_or(agent::PrEntry{}).gate_cmd == "bin/check");
    r.trees->fails = "git is not installed";
    bash("main", "bin/check", "/repo");
    CHECK(gate_of("main", 15, "/repo") == "bin/check");
    CHECK(r.checks().back() == "bin/check, not known whether it still holds: git is not installed");
}

TEST_CASE("run facts: a gate that another agent overruled goes as it stands now", "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.read_with(std::make_unique<app::test::FakeTrees>());
    facts.begin({});
    ran(facts, "main", with_args("1", "bash", {{"command", "bin/check"}}), "exit=0 (3 s)\nok");
    ran(facts,
        "worker:a",
        with_args("2", "bash", {{"command", "bin/check"}}),
        "exit=1 (3 s)\n1 failed",
        true);
    ran(facts,
        "main",
        with_args("3", "bash", {{"command", "gh pr create --fill"}}),
        "exit=0 (1 s)\nhttps://github.com/o/r/pull/12");
    const auto pr = facts.ledger().find(12).value_or(agent::PrEntry{});
    CHECK(pr.state == "open");
    CHECK(pr.gate_cmd == "bin/check");
    CHECK(pr.gate_exit == 1); // in the same checkout: not the 0 main saw
}

TEST_CASE("run facts: a PR is the one's who opened it, whoever merges it", "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.read_with(std::make_unique<app::test::FakeTrees>());
    facts.begin({});
    ran(facts,
        "worker:a",
        with_args("1", "bash", {{"command", "gh pr create --fill"}}),
        "exit=0 (1 s)\nhttps://github.com/o/r/pull/12");
    for (const int number : {12, 9}) {
        ran(facts,
            "main",
            with_args("2", "pr_write", {{"action", "merge"}, {"pr", number}}),
            std::format("PR #{} merged: merge sha abc (head d1e2 via squash)", number));
    }
    CHECK(facts.ledger().find(12).value_or(agent::PrEntry{}).by == "worker:a");
    CHECK(facts.ledger().find(9).value_or(agent::PrEntry{}).by.empty()); // nobody said who did
}

TEST_CASE("run facts: a PR goes with the gate that ran last, a red one too", "[app][ledger]") {
    RunFacts facts{"/repo"};
    facts.read_with(std::make_unique<app::test::FakeTrees>());
    facts.begin({});
    ran(facts, "main", with_args("1", "bash", {{"command", "bin/check"}}), "exit=0 (3 s)\nok");
    ran(facts,
        "main",
        with_args("2", "bash", {{"command", "bin/check 2>&1 | tail -5"}}),
        "exit=0 (3 s)\n1 failed\n[exit codes of the pipe: 1 0]");
    // Opened, though what followed on the line failed.
    ran(facts,
        "main",
        with_args("3", "bash", {{"command", "gh pr create --fill && gh pr checks --watch"}}),
        "exit=1 (9 s)\nhttps://github.com/o/r/pull/12\nbuild\tfail",
        true);
    const auto pr = facts.ledger().find(12).value_or(agent::PrEntry{});
    CHECK(pr.number == 12);
    CHECK(pr.state == "open");
    CHECK(pr.gate_cmd == "bin/check");
    CHECK(pr.gate_exit == 1);
}

TEST_CASE("run facts: a command timed before and after an edit, not over a scratch file", "[app]") {
    app::test::FactsRig r;
    r.facts->begin({});
    const auto report = [&r](std::string said) {
        r.end("main",
              r.start("main", "bash", {{"command", "python3 report.py > /tmp/out"}}),
              std::move(said));
    };
    report("exit=0 (34012 ms)");
    r.end("main", r.start("main", "write", {{"path", "/tmp/lol-1/scratchpad/7/x.py"}}), "wrote");
    report("exit=0 (200 ms)"); // the first run left its caches warm
    CHECK(r.facts->timings().empty());

    r.facts->begin({});
    report("exit=0 (34012 ms)");
    r.end("main", r.start("main", "edit", {{"path", "/repo/report.py"}}), "edited", true);
    report("exit=0 (33012 ms)");
    r.end("main", r.start("main", "edit", {{"path", "/repo/report.py"}}), "edited /repo/report.py");
    report("exit=0 (200 ms)");
    CHECK(r.facts->timings() == std::vector<std::string>{"python3 report.py 33 s → 0.2 s"});
}

TEST_CASE("run facts: a page that nobody looked at since it changed is named", "[app]") {
    // Seen in three runs: new pages, no browser on the machine, "Deferred: none" in the report.
    const lol::test::TempDir dir;
    RunFacts facts{dir.path()};
    facts.begin({});
    int n = 0;
    const auto done = [&](std::string name, boost::json::object args, bool error = false) {
        auto c = call(std::to_string(++n), std::move(name));
        c.args = std::move(args);
        facts.on_tool("main", c);
        facts.on_tool_result("main", result(c.id, error));
    };
    using Paths = std::vector<std::string>;
    std::filesystem::create_directories(dir / "templates");
    for (const auto* const file : {"templates/a.html", "style.css", "gone.css", "app.py"}) {
        std::ofstream(dir / file) << "x";
        done("write", {{"path", file}});
    }
    std::filesystem::remove(dir / "gone.css");
    done("edit", {{"path", (dir / "style.css").string()}}); // the same file, named another way
    CHECK(facts.unseen_pages() == Paths{"templates/a.html", "style.css"});
    CHECK(facts.files().size() == 4);

    done("web", {{"urls", "http://127.0.0.1:5000"}, {"look", "phone"}}, true); // no browser here
    done("web", {{"urls", "http://127.0.0.1:5000"}});                          // its text alone
    done("read", {{"path", "logo.png"}});
    CHECK(facts.unseen_pages().size() == 2);
    const std::vector<std::pair<std::string, boost::json::object>> looks{
        {"web", {{"urls", "http://127.0.0.1:5000"}, {"look", "phone"}}},
        {"mcp", {{"server", "browser"}, {"tool", "browser_take_screenshot"}}},
        {"read", {{"path", "tmp/shot.png"}}}};
    for (const auto& [name, args] : looks) {
        CAPTURE(name);
        done(name, args);
        CHECK(facts.unseen_pages().empty());
        done("edit", {{"path", "style.css"}}); // and changed again
        CHECK(facts.unseen_pages() == Paths{"style.css"});
    }
    // A page that was shown under the name of its file is that one, with the styles it has; which
    // files a route shows nobody can tell. The web tool says of each address how it went.
    const auto write = [&](std::initializer_list<std::string_view> files) {
        for (const auto file : files) {
            std::filesystem::create_directories((dir / file).parent_path());
            std::ofstream(dir / file) << "x";
            done("write", {{"path", file}});
        }
    };
    const auto shown = [](std::string_view path) {
        return std::format("## http://localhost:5000{}\ntitle: T\nviewport: 390×844 (phone)\n\n"
                           "outline:\n- heading \"T\"\n\nscreenshot: /tmp/a.png\n\n",
                           path);
    };
    const auto failed = [](std::string_view path) {
        return std::format("## http://localhost:5000{}\nerror: no answer in 20 s\n\n", path);
    };
    const auto look = [&](std::string said) {
        auto c = call(std::to_string(++n), "web");
        c.args = {{"urls", boost::json::array{"localhost:5000"}}, {"look", "phone"}};
        facts.on_tool("main", c);
        facts.on_tool_result("main", {.call_id = c.id, .content = std::move(said)});
        return facts.unseen_pages();
    };
    write({"index.html", "about.html", "docs.html", "style.css"});
    CHECK(look(shown("/about.html?a=1#top")) == Paths{"index.html", "docs.html"});
    CHECK(look(shown("/site/docs.html")) == Paths{"index.html"});
    CHECK(look(shown("/")).empty());
    // One that failed was not looked at, whatever else the call showed.
    write({"index.html", "about.html", "docs.html"});
    CHECK(look(shown("/about.html") + failed("/docs.html")) == Paths{"index.html", "docs.html"});
    CHECK(look(shown("/") + failed("/docs.html")) == Paths{"docs.html"});
    CHECK(look(failed("/docs.html") + shown("/docs.html")).empty()); // on a phone, not a desktop
    // Of two with one name it is the one at that address. A layout is opened by no name of its own.
    write({"index.html",
           "blog/index.html",
           "_layouts/default.html",
           "src/includes/head.html",
           "about.html"});
    CHECK(look(shown("/index.html")) == Paths{"blog/index.html", "about.html"});
    CHECK(look(shown("/blog/index.html")) == Paths{"about.html"});
    CHECK(look(shown("/about.html")).empty());
    done("edit", {{"path", "style.css"}});
    facts.begin({});
    CHECK(facts.unseen_pages().empty());
}

TEST_CASE("run facts: a check in the scratchpad has no row beside one of the user's files",
          "[app]") {
    // Seen under a green run: `unknown  cd /tmp/…/scratchpad/… && npx playwright … (exit 0), not
    // known whether it still holds: this folder is not in a git repository`.
    RunFacts facts{"/repo"};
    facts.begin({});
    int n = 0;
    const auto ran = [&](std::string line, std::string said) {
        auto c = call(std::to_string(++n), "bash");
        c.args = {{"command", std::move(line)}};
        facts.on_tool("main", c);
        facts.on_tool_result("main", {.call_id = c.id, .content = std::move(said)});
    };
    const auto pad = "cd " + (lol::config::scratchpads_root() / "4f").string() + " && ";
    ran(pad + "npm test", "exit=0 (3 ms)");
    ran(pad + "for i in 1 2; do make test; done", "exit=0 (3 ms)");
    CHECK(facts.check_rows().unknown.size() == 2); // all there is
    ran("npm test", "exit=0 (3 ms)");
    const auto rows = facts.check_rows().unknown;
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].starts_with("npm test (exit 0)"));
    ran(pad + "make lint", "exit=2 (3 ms)"); // red: that may well be news
    CHECK(std::ranges::any_of(facts.check_rows().unknown,
                              [](const auto& row) { return row.contains("make lint (exit 2)"); }));
}

TEST_CASE("run facts: a red check in the repo's tmp/ or elsewhere in /tmp keeps its row", "[app]") {
    // Seen: `cd tmp/build && ./test.sh` ended red, and the report had only the green one after it.
    for (const std::string_view dir : {"tmp/build", "/tmp/build", "/tmp/x/scratchpad/build"}) {
        CAPTURE(dir);
        RunFacts facts{"/repo"};
        facts.begin({});
        for (const auto& [line, said] :
             {std::pair{std::format("cd {} && make test", dir), "exit=3 (3 ms)"},
              std::pair{std::format("cd {} && make lint", dir), "exit=0 (3 ms)"},
              std::pair{std::string{"npm test"}, "exit=0 (3 ms)"}}) {
            auto c = call(line, "bash");
            c.args = {{"command", line}};
            facts.on_tool("main", c);
            facts.on_tool_result("main", {.call_id = c.id, .content = said});
        }
        const auto rows = facts.check_rows().unknown;
        const auto has = [&](std::string_view what) {
            return std::ranges::any_of(rows, [&](const auto& row) { return row.contains(what); });
        };
        CHECK(has("make test (exit 3)"));
        CHECK(has("make lint (exit 0)"));
        CHECK(has("npm test (exit 0)"));
    }
}
