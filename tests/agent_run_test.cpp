#include "lol/agent/ask.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/pr_ledger.hpp"
#include "lol/agent/run.hpp"

#include "support/agent_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using namespace std::chrono_literals;

constexpr std::string_view kJudgePrompt =
    "GOAL={{goal}}\nITEMS={{done_when}}\nEVIDENCE={{evidence}}";

constexpr std::string_view kReport =
    "Done.\nChanged: a.cpp\nVerified: make test → 0\nDeferred: none\nNext: nothing";

std::string verdict(bool met, std::vector<std::string> gaps = {}, bool progress = true) {
    boost::json::array g(gaps.begin(), gaps.end());
    return boost::json::serialize(boost::json::object{
        {"verdict", met ? "met" : "not_met"}, {"gaps", g}, {"progress", progress}});
}

struct Rig {
    FakeProvider model;
    FakeProvider judge_model;
    FakeTools tools;
    FakeShell shell;
    RecordingObserver observer;
    TempDir dir;
    CommandLog commands;
    PrLedger ledger;
    Goal goal{"make the tests pass"};
    std::function<std::string()> strongest{};
    std::function<std::vector<std::string>()> running{};
    std::vector<std::string> models_after{};

    Rig() {
        shell.on("git diff --numstat", 0, "");
        shell.on("git diff --raw", 0, "");
        shell.on("git status --porcelain", 0, "");
        shell.on("command -v gh", 127, "");
        tools.add("bash", [](const auto& c, const auto&) {
            return ok(c,
                      std::format("exit=0 (1 ms)\n{}",
                                  std::string_view(c.args.at("command").as_string())));
        });
    }

    Services services() {
        return Services{model,
                        tools,
                        observer,
                        dir.path(),
                        dir.path() / "tmp/lol",
                        nullptr,
                        &commands,
                        nullptr,
                        [this] { return goal.pins(); }};
    }
};

RunResult drive_rig(Rig& rig, std::string prompt) {
    return run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::string p) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            Agent agent(ex2, spec, r.services());
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            ev.use_ledger(&r.ledger);
            Judging judging{judge, ev, r.commands};
            judging.judge_backoff = 1ms;
            judging.strongest = r.strongest;
            judging.running = r.running;
            auto result = co_await drive(agent, r.goal, std::move(p), &judging, r.observer);
            r.models_after = agent.spec().models;
            co_return result;
        }(ex, rig, std::move(prompt));
    });
}

Message cut(Message m) {
    m.stop = lol::provider::StopReason::max_tokens;
    return m;
}

} // namespace

TEST_CASE("run: a cut judge reply is asked again and never fails the run", "[agent][run]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(cut(say(R"({"verdict": "me)")));
    rig.judge_model.push(FakeProvider::Reply(std::unexpected(fake_error(503, "overloaded"))));
    rig.judge_model.push(say(verdict(true)));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    CHECK(rig.judge_model.requests().size() == 3);
}

TEST_CASE("run: a judge that never answers defers the run, its work kept", "[agent][run]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond([](const auto&) { return FakeProvider::Reply(say("looks fine")); });
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(rig.judge_model.requests().size() == kJudgeTries);
    CHECK(result.report.starts_with(kReport));
    CHECK(result.report.contains("Deferred: the judge gave no verdict after 5 tries"));
}

TEST_CASE("run: the judge's reply room is clamped to the model's limits", "[agent][run]") {
    Rig rig;
    rig.judge_model.known = ModelLimits{.window = 16000, .max_output = 0, .images = std::nullopt};
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict(true)));
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    REQUIRE(rig.judge_model.requests().size() == 1);
    CHECK(rig.judge_model.requests()[0].max_tokens == 4000);
}

TEST_CASE("run: a big change is shown by its size and the run's PRs, and needs no review",
          "[agent][run]") {
    Rig rig;
    rig.shell.on("git diff --numstat", 0, std::string("2400\t100\tsrc/big.cpp\0", 21));
    rig.ledger.upsert({.number = 12, .head_sha = "bbbbbbbbbbbb", .state = "open", .ci = "green"});
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict(true)));
    const auto result = drive_rig(rig, "go");
    CHECK(result.status == RunResult::Status::met);
    const auto first = last_text(rig.judge_model.requests()[0]);
    CHECK(first.contains("This run's PRs, as its own tools reported them:\n#12 open head="
                         "bbbbbbbbbbbb ci=green"));
    CHECK(first.contains("Size: 1 files, +2400 -100 (2500 lines changed); test files: 0 of 1"));
    CHECK_FALSE(first.contains("review"));
}

TEST_CASE("run: a proof outlives the evidence window and the log's ring", "[agent][run]") {
    Rig rig;
    rig.model.push(
        calls({call("d", "done_when", {{"items", boost::json::array{"tests pass", "docs"}}})}));
    rig.model.push(calls({call("b0", "bash", {{"command", "make test"}})}));
    rig.model.push(say(std::string(kReport)));
    std::vector<lol::provider::ToolCall> many;
    for (int i = 0; i < 450; ++i) { // past both the 80 shown and the 400 kept
        many.push_back(call(std::format("r{}", i), "bash", {{"command", std::format("ls {}", i)}}));
    }
    rig.model.push(calls(std::move(many)));
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(R"({"verdict": "not_met", "gaps": ["docs"], "progress": true,
                                "proved": [{"item": 1, "call": 2}, {"item": 9, "call": 2}]})"));
    rig.judge_model.push(say(verdict(true)));
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            std::vector<LocalTool> local{done_when_tool(r.goal)};
            ToolSet tools(r.tools, std::move(local));
            Services s = r.services();
            Services with_tools{s.model,
                                tools,
                                s.observer,
                                s.cwd,
                                s.scratch_dir,
                                s.inbox,
                                s.commands,
                                s.compactor,
                                s.pins};
            Agent agent(ex2, spec, with_tools);
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            judging.judge_backoff = 1ms;
            co_return co_await drive(agent, r.goal, "go", &judging, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::met);
    const auto proofs = rig.commands.proofs();
    REQUIRE(proofs.size() == 1);
    CHECK(proofs[0].item == "tests pass");
    CHECK(proofs[0].call.seq == 2);
    CHECK(proofs[0].call.command == "make test");
    const auto second = last_text(rig.judge_model.requests()[1]);
    CHECK(second.contains("Proved earlier in this run"));
    CHECK(second.contains("- item \"tests pass\": #2 [main] make test → exit 0\n"));
    CHECK_FALSE(second.contains("- #2 [main]")); // no longer in the list itself
    CHECK(rig.commands.size() == 452);
}

TEST_CASE("run: a piece out of rungs runs once on the strongest model before it is deferred",
          "[agent][run][ladder]") {
    Rig rig;
    rig.strongest = [] { return std::string("strong-model"); };
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"bug"}, false))); });
    for (int i = 0; i < 6; ++i) { // each round a new fact, and no progress
        rig.model.push(calls(
            {call(std::format("b{}", i), "bash", {{"command", std::format("echo idea {}", i)}})}));
        rig.model.push(say(std::format("Tried {}.\nChanged: none\nVerified: none", i)));
    }
    const auto result = drive_rig(rig, "fix the bug");
    CHECK(result.status == RunResult::Status::deferred);
    const auto reqs = rig.model.requests();
    REQUIRE(reqs.size() == 12); // one try on it, not a second climb of the ladder
    CHECK(reqs[9].model == "main-model");
    CHECK(reqs[10].model == "strong-model");
    CHECK(last_text(reqs[10]).contains("runs once more on strong-model"));
    CHECK(reqs[11].model == "strong-model");
    CHECK(result.report.contains("Deferred: no progress after all 4 escalation rungs."));
    CHECK(result.report.ends_with("- once more on strong-model: still open: bug"));
    CHECK(rig.models_after == std::vector<std::string>{"main-model"});
    CHECK(rig.observer.notices.size() == 1);
}

TEST_CASE("run: with no stronger model the ladder defers as before", "[agent][run][ladder]") {
    Rig rig;
    rig.strongest = [] { return std::string("main-model"); };
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say(verdict(false, {"bug"}, false))); });
    for (int i = 0; i < 5; ++i) {
        rig.model.push(calls(
            {call(std::format("b{}", i), "bash", {{"command", std::format("echo idea {}", i)}})}));
        rig.model.push(say(std::format("Tried {}.", i)));
    }
    CHECK(drive_rig(rig, "fix the bug").status == RunResult::Status::deferred);
    CHECK(rig.model.requests().size() == 10);
}

TEST_CASE("run: waits count again once the evidence moves", "[agent][run]") {
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    int turn = 0;
    rig.model.respond([&](const auto& req) {
        if (!req.messages.empty() && req.messages.back().role == lol::provider::Role::user &&
            last_text(req).contains("Not done yet")) {
            return FakeProvider::Reply(say("asked again"));
        }
        ++turn;
        if (turn % 2 == 1) { // a new change each time: the work moves
            rig.shell.on("git diff --numstat", 0, std::format("{}\t0\ta.cpp", turn) + '\0');
            return FakeProvider::Reply(calls({call(
                std::format("b{}", turn), "bash", {{"command", std::format("t {}", turn)}})}));
        }
        return FakeProvider::Reply(say("Running the suite."));
    });
    int asked = 0;
    rig.judge_model.respond([&](const auto&) {
        rig.tools.news->push("the suite printed more");
        return FakeProvider::Reply(say(
            ++asked > 10 ? verdict(true)
                         : R"({"verdict":"not_met","gaps":["x"],"wait":true,"progress":true})"));
    });
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    CHECK(asked == 11);
    for (const auto& req : rig.model.requests()) {
        CHECK_FALSE(last_text(req).contains("Not done yet")); // every round waited
    }
}

TEST_CASE("watchdog: an item far slower than the run's median escalates, once per doubling",
          "[agent][run]") {
    const auto t0 = std::chrono::steady_clock::time_point{};
    Watchdog dog({.at = t0, .spent = 0});
    CHECK_FALSE(dog.overdue({.at = t0 + 1h, .spent = 100})); // no median yet
    dog.close({.at = t0 + 10s, .spent = 1});
    dog.close({.at = t0 + 20s, .spent = 2});
    CHECK(dog.closed() == 2);
    CHECK_FALSE(dog.overdue({.at = t0 + 45s, .spent = 2.5}));
    const auto first = dog.overdue({.at = t0 + 51s, .spent = 2.5});
    CHECK(first.value_or("").contains("3x the median wall time"));
    CHECK_FALSE(dog.overdue({.at = t0 + 70s, .spent = 2.5})); // the next bound is 6x
    CHECK(dog.overdue({.at = t0 + 81s, .spent = 2.5}));
    dog.close({.at = t0 + 90s, .spent = 3}); // closed: the bound starts over
    const auto spend = dog.overdue({.at = t0 + 91s, .spent = 50});
    CHECK(spend.value_or("").contains("median spend"));
}

TEST_CASE("run: a server that restarts every round holds the run for a while only",
          "[agent][run]") {
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    int restarts = 0;
    // What runs in the background and what was checked change every round; the work never does.
    rig.running = [&restarts] {
        return std::vector<std::string>{std::format("server (restart {})", restarts)};
    };
    int turn = 0;
    rig.model.respond([&](const auto&) {
        ++turn;
        if (turn % 2 == 1) {
            return FakeProvider::Reply(
                calls({call(std::format("b{}", turn),
                            "bash",
                            {{"command", std::format("curl :8080 #{}", turn)}})}));
        }
        return FakeProvider::Reply(say("It starts again."));
    });
    int asked = 0;
    rig.judge_model.respond([&](const auto&) {
        ++restarts;
        rig.tools.news->push("the server died");
        ++asked;
        // Met once lol stopped waiting and sent the agent back: the waits ran out.
        bool climbed = false;
        for (const auto& req : rig.model.requests()) {
            climbed = climbed || last_text(req).contains("Not done yet");
        }
        return FakeProvider::Reply(
            say(climbed || asked > 40
                    ? verdict(true)
                    : R"({"verdict":"not_met","gaps":["x"],"wait":true,"progress":true})"));
    });
    CHECK(drive_rig(rig, "go").status == RunResult::Status::met);
    CHECK(asked == 8); // six waits, then the ladder's turn, then the verdict
}

TEST_CASE("watchdog: two items proved by one verdict count as two, each with half the time",
          "[agent][run]") {
    const auto t0 = std::chrono::steady_clock::time_point{};
    Watchdog dog({.at = t0, .spent = 0});
    dog.close({.at = t0 + 20s, .spent = 2}, 2);
    CHECK(dog.closed() == 2); // the median exists: a third item is watched from now on
    CHECK_FALSE(dog.overdue({.at = t0 + 49s, .spent = 2}));
    CHECK(dog.overdue({.at = t0 + 51s, .spent = 2}).value_or("").contains("3x the median"));
}

TEST_CASE("run: an ask with nobody at the keyboard ends the run after its step, unjudged",
          "[agent][run]") {
    Rig rig;
    rig.model.push(calls(
        {call("a1",
              "ask",
              boost::json::parse(R"({"questions":[{"q":"Host?","options":["pages","netlify"]}]})")
                  .as_object()),
         call("b1", "bash", {{"command", "ls"}})}));
    rig.model.push(say(std::string(kReport))); // never asked for: the run stopped
    Asking asking(
        nullptr,
        AskMode::stop,
        {},
        [] { return false; },
        [](std::string_view t) { return std::string(t); });
    std::vector<lol::provider::Message> history;
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, Asking& a, auto& kept) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            ToolSet tools(r.tools, {a.tool()});
            Services s = r.services();
            Agent agent(ex2,
                        spec,
                        Services{s.model,
                                 tools,
                                 s.observer,
                                 s.cwd,
                                 s.scratch_dir,
                                 s.inbox,
                                 s.commands,
                                 s.compactor,
                                 s.pins});
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            auto out = co_await drive(agent, r.goal, "go", &judging, r.observer);
            kept = agent.history();
            co_return out;
        }(ex, rig, asking, history);
    });
    CHECK(result.status == RunResult::Status::asked);
    CHECK(rig.model.requests().size() == 1);
    CHECK(rig.judge_model.requests().empty());
    REQUIRE(asking.pending().size() == 1);
    CHECK(asking.pending()[0].text == "Host?");
    // Both calls of the step ran, and their results are in the history the next run goes on with.
    const auto said = last_text(history);
    CHECK(said.contains("the run stops after this step"));
    CHECK(said.contains("exit=0 (1 ms)\nls"));
}
