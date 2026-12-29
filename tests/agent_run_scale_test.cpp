// A program of 12 PRs from one ask, end to end through a recorded provider: the run's own tools
// fill the PR ledger (gate, CI, head, merge, review), and the judge reaches `met` on what the
// ledger and the proofs show, past the 80 calls the evidence lists (plan 2026/12/18/101 slice 09).

#include "lol/agent/judge.hpp"
#include "lol/agent/run.hpp"
#include "lol/app/run_facts.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;

constexpr int kPrs = 12;

// The last PR's gate ran on what the checkout still holds, with the merges before it.
asio::awaitable<std::vector<CheckFact>> last_gate() {
    std::vector<CheckFact> out;
    out.push_back({.command = "bin/check",
                   .tree = CheckFact::Tree::same,
                   .top = "/shop",
                   .call = {.agent = "main", .id = "g12"}});
    co_return out;
}

std::string sha_of(int pr) {
    return std::format("{:08x}{:032x}", 0xabcdef00U + static_cast<unsigned>(pr), pr);
}

int pr_arg(const lol::provider::ToolCall& c) {
    return static_cast<int>(c.args.at("pr").as_int64());
}

} // namespace

TEST_CASE("run: twelve merged PRs reach met", "[agent][run][e2e]") {
    FakeProvider model;
    FakeProvider judge_model;
    FakeTools tools;
    FakeShell shell;
    TempDir dir;
    CommandLog commands;
    Goal goal{"ship the migration as a program of PRs"};
    lol::app::RunFacts facts{dir.path()};
    facts.begin({});

    std::string numstat;
    for (int i = 1; i <= kPrs; ++i) {
        numstat += std::format("300\t0\tsrc/m{}.cpp", i) + std::string(1, '\0');
    }
    shell.on("git diff --numstat", 0, numstat);
    shell.on("git diff --cached --raw", 0, "");
    shell.on("git status --porcelain", 0, "");
    shell.on("command -v gh", 127, "");

    int next_pr = 0;
    tools.add("pr_write", [&](const auto& c, const auto&) {
        if (c.args.at("action").as_string() == "create") {
            ++next_pr;
            return ok(c,
                      std::format("created PR #{} https://github.com/o/r/pull/{}\nnext: pr "
                                  "{{action: \"wait\"}}",
                                  next_pr,
                                  next_pr));
        }
        const int pr = pr_arg(c);
        return ok(c,
                  std::format("PR #{} merged: merge sha {:07x} (head {} via squash); branch "
                              "deleted\nhttps://github.com/o/r/pull/{}",
                              pr,
                              pr,
                              sha_of(pr),
                              pr));
    });
    tools.add("pr", [&](const auto& c, const auto&) {
        const int pr = pr_arg(c);
        return ok(c,
                  std::format("verdict: green — every check passed\npr: #{} (OPEN) "
                              "https://github.com/o/r/pull/{}\nhead: {}\nchecks:\n  ✓ ci · "
                              "success\n",
                              pr,
                              pr,
                              sha_of(pr)));
    });
    tools.add("task", [](const auto& c, const auto&) {
        return ok(c, "agent review:1 · 800 tok · 1m\nNothing blocking.\nFindings: 1\nOpen: 0");
    });
    tools.add("edit", [](const auto& c, const auto&) { return ok(c, "edited: +300 −0"); });
    tools.add("bash", [](const auto& c, const auto&) {
        return ok(
            c, std::format("exit=0 (2 s)\n{}", std::string_view(c.args.at("command").as_string())));
    });

    model.push(calls({call(
        "d", "done_when", {{"items", boost::json::array{"all 12 PRs merged, each green"}}})}));
    for (int i = 1; i <= kPrs; ++i) {
        const auto id = [i](std::string_view what) { return std::format("{}{}", what, i); };
        // Each PR edits its module first: the same gate after new work is no loop.
        model.push(calls({call(id("e"), "edit", {{"path", std::format("src/m{}.cpp", i)}}),
                          call(id("g"), "bash", {{"command", "bin/check"}}),
                          call(id("c"), "pr_write", {{"action", "create"}, {"base", "main"}}),
                          call(id("s"), "pr", {{"pr", i}}),
                          call(id("r"),
                               "task",
                               {{"role", "review"},
                                {"prompt", std::format("Review PR #{} at {}", i, sha_of(i))}}),
                          call(id("w"), "pr_write", {{"action", "merge"}, {"pr", i}})}));
        for (int filler = 0; filler < 8; ++filler) { // reads that push the proof out of view
            model.push(calls({call(std::format("l{}-{}", i, filler),
                                   "bash",
                                   {{"command", std::format("ls src/m{}", filler)}})}));
        }
    }
    model.push(say("Shipped.\nChanged: 12 PRs\nVerified: bin/check → 0\nDeferred: none\nNext: "
                   "none"));
    model.push(say("Shipped.\nChanged: 12 PRs\nVerified: bin/check → 0\nDeferred: none\nNext: "
                   "none"));
    // A strict judge: met only when every PR of the ledger is merged, green and its proof kept.
    judge_model.respond([](const auto& req) {
        const auto text = last_text(req);
        std::size_t merged = 0;
        for (auto at = text.find(" merged base=main"); at != std::string::npos;
             at = text.find(" merged base=main", at + 1)) {
            ++merged;
        }
        if (merged == kPrs && text.contains("ci=green") &&
            text.contains("- item \"all 12 PRs merged, each green\": #3 [main] bin/check")) {
            return FakeProvider::Reply(say(R"({"verdict": "met", "gaps": [], "progress": true})"));
        }
        return FakeProvider::Reply(say(R"({"verdict": "not_met", "gaps": ["prove it"],
                                          "progress": true, "proved": [{"item": 1, "call": 3}]})"));
    });

    const auto result = run_async([&](auto ex) {
        return [](auto ex2,
                  FakeProvider& m,
                  FakeProvider& j,
                  FakeTools& t,
                  FakeShell& sh,
                  TempDir& d,
                  CommandLog& log,
                  Goal& g,
                  lol::app::RunFacts& f) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            std::vector<LocalTool> local{done_when_tool(g)};
            ToolSet toolset(t, std::move(local));
            Agent agent(
                ex2,
                spec,
                Services{
                    m, toolset, f, d.path(), d.path() / "tmp/lol", nullptr, &log, nullptr, [&g] {
                        return g.pins();
                    }});
            Judge judge(j, "judge-model", "GOAL={{goal}}\nITEMS={{done_when}}\nEV={{evidence}}");
            EvidenceCollector ev(sh, d.path(), "abc123");
            ev.use_ledger(&f.ledger());
            Judging judging{judge, ev, log};
            judging.judge_backoff = std::chrono::milliseconds{1};
            sh.on("git merge-base --is-ancestor", 0, "");
            judging.checks = [] { return last_gate(); };
            co_return co_await drive(agent, g, "ship it", &judging, f);
        }(ex, model, judge_model, tools, shell, dir, commands, goal, facts);
    });

    INFO(result.report);
    REQUIRE(result.status == RunResult::Status::met);
    REQUIRE(result.verdicts.size() == 2); // the proof named once, then held for good
    CHECK_FALSE(result.verdicts[0].met);
    CHECK(result.verdicts[1].met);
    const auto prs = facts.ledger().entries();
    REQUIRE(prs.size() == kPrs);
    for (const auto& pr : prs) {
        CHECK(pr.state == "merged");
        CHECK(pr.gate_cmd == "bin/check");
        CHECK(pr.ci == "green");
        REQUIRE(pr.reviews.size() == 1);
        CHECK(pr.reviews[0].head_sha == pr.head_sha);
    }
    REQUIRE(commands.proofs().size() == 1);
    CHECK(commands.proofs()[0].call.command == "bin/check");
}
