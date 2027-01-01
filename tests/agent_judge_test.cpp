#include "lol/agent/change_shown.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/run.hpp"
#include "lol/tools/state.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/steady_timer.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;

constexpr std::string_view kJudgePrompt =
    "GOAL={{goal}}\nITEMS={{done_when}}\nEVIDENCE={{evidence}}";

constexpr std::string_view kReport =
    "Tests fixed.\nChanged: a.cpp\nVerified: make test → 0\nDeferred: none\nNext: nothing";

std::string verdict_json(bool met, std::vector<std::string> gaps = {}, bool progress = true) {
    boost::json::array g;
    for (auto& s : gaps) {
        g.emplace_back(s);
    }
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
    Goal goal{"make the tests pass"};

    Rig() {
        shell.on("git diff --numstat", 0, "");
        shell.on("git status --porcelain", 0, "");
        shell.on("command -v gh", 127, "");
        tools.add("bash", [this](const auto& c, const auto&) {
            auto cmd = std::string(c.args.at("command").as_string());
            auto r = run_sh(dir.path(), cmd);
            return ok(c, std::format("exit={} (1 ms)\n{}", r.exit_code, r.output));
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

RunResult drive_with_judge(Rig& rig, std::string prompt) {
    return run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::string p) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false; // as in a judged run of the app
            Agent agent(ex2, spec, r.services());
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            judging.judge_backoff = std::chrono::milliseconds{1};
            co_return co_await drive(agent, r.goal, std::move(p), &judging, r.observer);
        }(ex, rig, std::move(prompt));
    });
}

} // namespace

TEST_CASE("run: a suite the goal needs is waited for, also when the judge does not say so",
          "[agent][judge]") {
    const bool says = GENERATE(true, false);
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    std::shared_ptr<void> suite; // runs in the background
    std::vector<std::jthread> later;
    bool passed = false;
    int turns = 0;
    rig.model.respond([&](const auto& request) {
        if (++turns == 1) { // in this run, after the agent was made
            suite = lol::tools::Reminders::expect(rig.tools.news, false);
        }
        passed = last_text(request).contains("the suite passed");
        if (passed) {
            // Its push has arrived; it may still be ringing the agent. Done with that while the
            // agent and its io_context live: a last reference held by this thread would outlive
            // them.
            later.clear();
        }
        return FakeProvider::Reply(
            say(std::string(passed ? kReport : std::string_view{"Waiting for the suite."})));
    });
    int asked = 0;
    rig.judge_model.respond([&](const auto&) {
        if (++asked == (says ? 1 : 2)) { // two answers without a new fact would end the run
            later.emplace_back([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds{50});
                rig.tools.news->push("the suite passed");
                suite.reset();
            });
        }
        return FakeProvider::Reply(
            say(passed ? verdict_json(true)
                       : std::format(R"({{"verdict":"not_met","gaps":["its result"]{}}})",
                                     says ? R"(,"wait":true)" : "")));
    });
    CHECK(drive_with_judge(rig, "go").status == RunResult::Status::met);
    CHECK(asked == (says ? 2 : 3)); // once per stop: waiting asks nobody
}

TEST_CASE("run: a server that is started again and again is no endless run", "[agent][judge]") {
    // A judge that calls every restart progress is held by the count of waits in all, and the
    // ladder after it.
    const auto [said, most] = GENERATE(table<const char*, int>({
        {R"({"verdict":"not_met","gaps":["x"],"progress":false,"wait":true})", 8},
        {R"({"verdict":"not_met","gaps":["x"],"progress":false})", 8},
        {R"({"verdict":"not_met","gaps":["x"],"wait":true})", 8},
        {R"({"verdict":"not_met","gaps":["x"],"wait":true,"progress":true})", 12},
    }));
    INFO(said);
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    rig.model.respond([&](const auto&) { return FakeProvider::Reply(say("It starts again.")); });
    int asked = 0;
    rig.judge_model.respond([&](const auto&) {
        rig.tools.news->push("the server died"); // and the agent starts it again
        return FakeProvider::Reply(say(++asked > 20 ? verdict_json(true) : std::string(said)));
    });
    CHECK(drive_with_judge(rig, "go").status == RunResult::Status::deferred);
    CHECK(asked <= most);
}

TEST_CASE("run: a server that never reports holds a run for a while at most", "[agent][judge]") {
    // The judge says nothing about waiting, or wrongly that the goal needs the server's result.
    const auto* said = GENERATE(R"({"verdict":"not_met","gaps":["x"]})",
                                R"({"verdict":"not_met","gaps":["x"],"wait":true})");
    INFO(said);
    Rig rig;
    rig.tools.news = std::make_shared<lol::tools::Reminders>();
    // Started in this run. It keeps printing, so its silence never ends it, and it never reports.
    std::shared_ptr<void> server;
    rig.model.respond([&](const auto&) {
        if (!server) {
            server = lol::tools::Reminders::expect(rig.tools.news, false);
        }
        return FakeProvider::Reply(say("It still runs."));
    });
    rig.judge_model.respond(
        [&](const auto&) { return FakeProvider::Reply(say(std::string(said))); });
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            Agent agent(ex2, spec, r.services());
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            judging.end_wait = std::chrono::milliseconds{50};
            co_return co_await drive(agent, r.goal, "go", &judging, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::deferred);
}

TEST_CASE("run: news that came with an Esc is not lost", "[agent][judge]") {
    Rig rig;
    const auto inbox = std::make_shared<Mailbox>();
    inbox->post(Mail{.from = "user", .text = "skip the suite"});
    const auto kept = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<std::string> {
            AgentSpec spec;
            spec.models = {"main-model"};
            auto services = r.services();
            services.inbox = std::move(box);
            Agent agent(ex2, spec, services);
            const bool came = co_await agent.news(Agent::Since::run);
            CHECK(came);
            agent.cancel();
            (void)co_await agent.run({});
            co_return last_text(agent.history());
        }(ex, rig, inbox);
    });
    CHECK_FALSE(kept.contains("skip the suite")); // it comes once,
    CHECK(inbox->count("user") == 1);             // with the turn the user is owed
}

TEST_CASE("run: a judge that waits for nothing sends the agent back as usual", "[agent][judge]") {
    Rig rig; // nothing runs in the background
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(R"({"verdict":"not_met","gaps":["the suite's result"],"wait":true})"));
    rig.model.push(say(std::string(kReport) + " really"));
    rig.judge_model.push(say(verdict_json(true)));
    CHECK(drive_with_judge(rig, "goal").status == RunResult::Status::met);
    REQUIRE(rig.model.requests().size() == 2);
    CHECK(last_text(rig.model.requests()[1]).contains("the suite's result"));
}

TEST_CASE("ladder: no progress climbs rung by rung, rung 4 failing stops with Deferred",
          "[agent][judge]") {
    Ladder ladder;
    Verdict v{false, {"tests still red"}, false};
    for (int rung = 1; rung <= 4; ++rung) {
        auto c = ladder.next(v, false, std::format("attempt {}: hypothesis {}", rung, rung));
        CHECK_FALSE(c.exhausted);
        CHECK(c.rung == rung);
        CHECK(c.turn.starts_with("Not done yet. Gaps:\n- tests still red\nContinue."));
        CHECK(c.turn.find(Ladder::rung_text(rung)) != std::string::npos);
    }
    CHECK(Ladder::rung_text(1).find("Change approach") != std::string::npos);
    CHECK(Ladder::rung_text(2).find("minimal repro") != std::string::npos);
    CHECK(Ladder::rung_text(3).find("parallel explorers") != std::string::npos);
    CHECK(Ladder::rung_text(4).find("Route around") != std::string::npos);
    auto last = ladder.next(v, false, "attempt 5: the lib is broken upstream");
    CHECK(last.exhausted);
    CHECK(last.deferred.starts_with("Deferred: no progress after all 4 escalation rungs."));
    for (int rung = 1; rung <= 4; ++rung) {
        CHECK(last.deferred.find(
                  std::format("- rung {}: still open: tests still red. Agent reported: attempt {}",
                              rung,
                              rung + 1)) != std::string::npos);
    }
    CHECK(last.deferred.find("Best hypothesis: attempt 5: the lib is broken upstream") !=
          std::string::npos);
}

TEST_CASE("ladder: progress at any rung resets it", "[agent][judge]") {
    Ladder ladder;
    Verdict v{false, {"gap"}, false};
    CHECK(ladder.next(v, false, "").rung == 1);
    CHECK(ladder.next(v, false, "").rung == 2);
    auto reset = ladder.next(v, true, "");
    CHECK(reset.rung == 0);
    CHECK(reset.turn == "Not done yet. Gaps:\n- gap\nContinue.");
    CHECK(ladder.next(v, false, "").rung == 1);
}

TEST_CASE("run: the judge says not_met, its gaps become the next turn, then met",
          "[agent][judge][e2e]") {
    Rig rig;
    rig.model.push(
        calls({call("d", "done_when", {{"items", boost::json::array{"make test exits 0"}}})}));
    rig.model.push(say(std::string(kReport)));
    rig.model.push(calls({call("b", "bash", {{"command", "true"}})}));
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict_json(false, {"run make test and show its exit code"})));
    rig.judge_model.push(say("Sure! " + verdict_json(true)));
    auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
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
            co_return co_await drive(agent, r.goal, "make the tests pass", &judging, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(result.verdicts.size() == 2);
    auto reqs = rig.model.requests();
    REQUIRE(reqs.size() == 4);
    CHECK(last_text(reqs[2]).starts_with(
        "Not done yet. Gaps:\n- run make test and show its exit code\nContinue."));
    auto jreqs = rig.judge_model.requests();
    REQUIRE(jreqs.size() == 2);
    CHECK(jreqs[0].model == "judge-model");
    CHECK(last_text(jreqs[0]).find("ITEMS=1. make test exits 0") != std::string::npos);
    CHECK(last_text(jreqs[1]).find("- #2 [main] true → exit 0") != std::string::npos);
    CHECK(rig.observer.saw("judge not_met"));
    CHECK(rig.observer.saw("judge met"));
}

TEST_CASE("run: a judge that fails over is reported like the agent's own; the fallback only then",
          "[agent][judge]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond([](const auto& req) {
        return req.model == "judge-a"
                   ? FakeProvider::Reply(std::unexpected(fake_error(429, "slow down")))
                   : FakeProvider::Reply(say(verdict_json(true)));
    });
    auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            Agent agent(ex2, spec, r.services());
            Judge judge(
                r.judge_model,
                [] { return std::vector<std::string>{"judge-a", "judge-b"}; },
                std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            co_return co_await drive(agent, r.goal, "go", &judging, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::met);
    const auto jreqs = rig.judge_model.requests();
    REQUIRE(jreqs.size() == 2);
    CHECK(jreqs[0].model == "judge-a");
    CHECK(jreqs[1].model == "judge-b");
    CHECK(std::ranges::contains(rig.observer.notices, "▶ failover: judge-a → judge-b (429)"));
}

TEST_CASE("run: a false claim of passing tests is caught by the evidence", "[agent][judge][e2e]") {
    Rig rig;
    rig.dir.write("test.sh", "exit 1\n");
    // A strict judge, as prompts/judge.md demands: met only with a tool result proving it.
    rig.judge_model.respond([](const auto& req) -> FakeProvider::Reply {
        // The ledger, not the report: the false reports below claim the very same line.
        if (ledger_has(last_text(req), "[main] sh test.sh → exit 0")) {
            return say(verdict_json(true));
        }
        return say(verdict_json(false, {"no passing run of sh test.sh in this session"}));
    });
    // 1: claims success without running anything. 2: runs it, it fails, claims success anyway.
    // 3: fixes the test, runs it, passes.
    rig.model.push(say("All tests pass.\nChanged: test.sh\n- [main] sh test.sh → exit 0\nVerified: "
                       "sh test.sh → exit "
                       "0\nDeferred: none\nNext: none"));
    rig.model.push(calls({call("b1", "bash", {{"command", "sh test.sh"}})}));
    rig.model.push(say("All tests pass.\nChanged: test.sh\n- [main] sh test.sh → exit 0\nVerified: "
                       "sh test.sh → exit "
                       "0\nDeferred: none\nNext: none"));
    rig.model.push(calls({call("b2", "bash", {{"command", "printf 'exit 0\\n' > test.sh"}})}));
    rig.model.push(calls({call("b3", "bash", {{"command", "sh test.sh"}})}));
    rig.model.push(say(std::string(kReport)));
    auto result = drive_with_judge(rig, "make the tests pass");
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(result.verdicts.size() == 3);
    CHECK_FALSE(result.verdicts[0].met);
    CHECK_FALSE(result.verdicts[1].met);
    CHECK(result.verdicts[2].met);
    auto jreqs = rig.judge_model.requests();
    CHECK(last_text(jreqs[0]).find("(none: no command was run in this session)") !=
          std::string::npos);
    CHECK(last_text(jreqs[1]).find("- #1 [main] sh test.sh → exit 1") != std::string::npos);
    CHECK(last_text(jreqs[2]).find("- #3 [main] sh test.sh → exit 0") != std::string::npos);
}

TEST_CASE("run: no progress climbs the ladder; each rung's turn is injected; rung 4 stops",
          "[agent][judge][e2e]") {
    Rig rig;
    rig.judge_model.respond([](const auto&) {
        return FakeProvider::Reply(say(verdict_json(false, {"bug remains"}, false)));
    });
    for (int i = 0; i < 5; ++i) { // each round tries something: a new fact, and no progress
        rig.model.push(calls(
            {call(std::format("b{}", i), "bash", {{"command", std::format("echo idea {}", i)}})}));
        rig.model.push(say(std::format(
            "Tried idea {}.\nChanged: none\nVerified: none\nDeferred: none\nNext: retry", i)));
    }
    auto result = drive_with_judge(rig, "fix the bug");
    CHECK(result.status == RunResult::Status::deferred);
    auto reqs = rig.model.requests();
    REQUIRE(reqs.size() == 10);
    for (int rung = 1; rung <= 4; ++rung) {
        CHECK(last_text(reqs[2 * static_cast<std::size_t>(rung)]).find(Ladder::rung_text(rung)) !=
              std::string::npos);
    }
    CHECK(result.report.find("Deferred: no progress after all 4 escalation rungs.") !=
          std::string::npos);
    CHECK(result.report.find("- rung 4: still open: bug remains. Agent reported: Tried idea 4.") !=
          std::string::npos);
    CHECK(rig.model.pending() == 0);
}

TEST_CASE("run: a gap that brings no new fact ends the run and says what is open, at once",
          "[agent][judge]") {
    Rig rig;
    rig.judge_model.respond([](const auto&) {
        return FakeProvider::Reply(say(verdict_json(false, {"show the test run"}, true)));
    });
    for (int i = 0; i < 2; ++i) { // claims, and never does a thing
        rig.model.push(say(std::string(kReport)));
    }
    const auto result = drive_with_judge(rig, "fix the bug");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(rig.judge_model.requests().size() == 2);
    CHECK(rig.model.requests().size() == 2);
    CHECK(result.report.starts_with(kReport));
    CHECK(result.report.contains("Not proven: "));
    CHECK(result.report.ends_with("Open:\n- show the test run"));
}

TEST_CASE("evidence: every tool call is a fact, with what came back", "[agent][judge]") {
    Rig rig;
    rig.tools.add("read", [](const auto& c, const auto&) { return ok(c, "1: def clamp(x):"); });
    rig.tools.add("grep", [](const auto& c, const auto&) {
        auto out = ok(c, "bad pattern");
        out.is_error = true;
        return out;
    });
    rig.tools.add("task", [](const auto& c, const auto&) {
        return ok(c, "agent a-1 · 10 tok\nThere are 3 functions.");
    });
    rig.model.push(calls({call("r", "read", {{"path", "calc.py"}})}));
    rig.model.push(calls({call("g", "grep", {{"pattern", "("}})}));
    rig.model.push(calls({call("t", "task", {{"prompt", "count the functions"}})}));
    rig.model.push(calls({call("b", "bash", {{"command", "echo out; exit 3"}})}));
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict_json(true)));
    CHECK(drive_with_judge(rig, "look").status == RunResult::Status::met);
    const auto seen = last_text(rig.judge_model.requests().at(0));
    INFO(seen);
    CHECK(seen.contains("\n- #1 [main] read {\"path\":\"calc.py\"} → ok\n  | 1: def clamp(x):\n"));
    CHECK(seen.contains("\n- #2 [main] grep {\"pattern\":\"(\"} → failed\n  | bad pattern\n"));
    CHECK(seen.contains("\n- #3 [main] task {\"prompt\":\"count the functions\"} → ok\n"));
    CHECK(seen.contains("  | There are 3 functions.\n"));
    CHECK(seen.contains("\n- #4 [main] echo out; exit 3 → exit 3\n"));
    CHECK(seen.contains("  | out\n"));
}

TEST_CASE("run: an answer may be reworded once when other gaps are named, not for ever",
          "[agent][judge]") {
    Rig rig;
    int n = 0;
    rig.judge_model.respond([&n](const auto&) {
        return FakeProvider::Reply(say(verdict_json(false, {std::format("gap {}", ++n)}, true)));
    });
    for (int i = 0; i < 3; ++i) {
        rig.model.push(say(std::format("Answer {}.\n{}", i, kReport)));
    }
    CHECK(drive_with_judge(rig, "explain").status == RunResult::Status::deferred);
    CHECK(rig.judge_model.requests().size() == 3);
}

TEST_CASE("judge: goal, items and evidence go through redaction", "[agent][judge]") {
    FakeProvider model;
    model.push(say(verdict_json(true)));
    const auto verdict = run_co(
        [](FakeProvider& m) -> asio::awaitable<bool> {
            Judge judge(m, "j", std::string(kJudgePrompt), [](std::string_view text) {
                std::string out(text);
                const auto at = out.find("SECRET");
                return at == std::string::npos ? out : out.replace(at, 6, "***");
            });
            Evidence ev;
            ev.commands = {{.agent = "main", .command = "env", .output = "KEY=SECRET"}};
            const auto v =
                co_await judge.judge("log in with SECRET", {"the page opens with SECRET"}, ev);
            co_return v.has_value();
        },
        model);
    CHECK(verdict);
    CHECK(last_text(model.requests().at(0)).contains("KEY=***"));
    CHECK(last_text(model.requests().at(0)).contains("log in with ***"));
    CHECK(last_text(model.requests().at(0)).contains("opens with ***"));
    CHECK_FALSE(last_text(model.requests().at(0)).contains("SECRET"));
}

TEST_CASE("judge: a private key's header in one part of the evidence takes no other with it",
          "[agent][judge]") {
    // Failure first: each call was scrubbed by itself, and then all of the question once more. A
    // name with digits in it reads like a piece of a key, so `- #1 grep … → exit 1` and
    // `- #2 go test … → exit 0` came to the judge as one row, `- #1 grep … → exit 0`; and an END
    // line in the third file took the second one with it.
    CommandLog log;
    const auto ran = [&log](std::string command, int exit, std::string output) {
        log.record({.agent = "main",
                    .command = std::move(command),
                    .exit_code = exit,
                    .output = excerpt("bash", output)});
    };
    ran(std::format("grep -rn -- '{}' src", kPemBegin), 1, "exit=1 (3 ms)");
    ran("go test -run TestParsePKCS8PrivateKey ./...", 0, "exit=0 (9 ms)\nok");
    ran(std::format("grep -rn -- '{}' .", kPemBegin), 0, std::format("a.go:1: {}", kPemBegin));
    ran("go vet -run Ed25519PublicKeyParser9 ./...", 2, "exit=2 (9 ms)\nPKCS8EncodedKeySpec1 lost");
    const auto file = [](std::string_view name, std::string_view line) {
        return std::format(
            "diff --git a/{0} b/{0}\n--- a/{0}\n+++ b/{0}\n@@ -1 +1 @@\n+{1}\n", name, line);
    };
    const std::string last = GENERATE("var end = \"-----END PRIVATE KEY-----\"",
                                      "var end = \"-----END CERTIFICATE-----\"",
                                      "x509.ParsePKCS8PrivateKey1(der)");
    Evidence ev;
    ev.commands = log.last(9);
    ev.change = change_shown(file("a_test.go", std::format("var head = \"{}\"", kPemBegin)) +
                             file("b_test.go", "\tt.Skip()") + file("c_test.go", last));
    ev.loosened = std::format("- a_test.go:1 `{}`", kPemBegin);
    ev.data = "- app.db (ParsePKCS8PrivateKey1)";
    ev.status_yml = std::format("find: \"{}\"", kPemBegin);
    ev.final_text = "Verified: go test -run TestParsePKCS8PrivateKey → exit 0";
    FakeProvider model;
    model.push(say(verdict_json(true)));
    const std::vector<std::string> items{
        std::format("`load()` refuses a file with nothing but `{}` in it", kPemBegin),
        "`go test -run TestParsePKCS8PrivateKey ./...` passes",
        "the docs name `-----END PRIVATE KEY-----`"};
    const auto judged = run_co(
        [](FakeProvider& m,
           const std::vector<std::string>& list,
           const Evidence& evidence) -> asio::awaitable<bool> {
            Judge judge(m, "j", std::string(kJudgePrompt), [](std::string_view text) {
                return lol::config::scrubbed(text, nullptr);
            });
            const auto v = co_await judge.judge("goal", list, evidence);
            co_return v.has_value();
        },
        model,
        items,
        ev);
    CHECK(judged);
    const auto asked = last_text(model.requests().at(0));
    INFO(asked);
    CHECK(asked.contains(
        "1. `load()` refuses a file with nothing but `«the header of a private key»` in it\n"
        "2. `go test -run TestParsePKCS8PrivateKey ./...` passes\n"
        "3. the docs name `-----END PRIVATE KEY-----`\n"));
    CHECK(asked.contains("- #1 [main] grep -rn -- '«the header of a private key»' src → exit 1\n"
                         "  | exit=1 (3 ms)\n"
                         "- #2 [main] go test -run TestParsePKCS8PrivateKey ./... → exit 0\n"));
    CHECK(asked.contains("  | a.go:1: «the header of a private key»\n"
                         "- #4 [main] go vet -run Ed25519PublicKeyParser9 ./... → exit 2\n"
                         "  | exit=2 (9 ms)\n  | PKCS8EncodedKeySpec1 lost\n"));
    CHECK(asked.contains("  | +var head = \"«the header of a private key»\"\n"));
    CHECK(asked.contains("--- b_test.go\n"));
    CHECK(asked.contains("  | +\tt.Skip()\n"));
    CHECK(asked.contains(last));
    CHECK(asked.contains("- app.db (ParsePKCS8PrivateKey1)"));
    CHECK(asked.contains("> Verified: go test -run TestParsePKCS8PrivateKey → exit 0"));
}

TEST_CASE("run: the form of a report never sends finished work back", "[agent][judge]") {
    Rig rig;
    std::string_view said;
    std::string_view shown;
    SECTION("a section is missing: lol says so") {
        said = "Fixed.\nChanged: calc.py\nVerified: make test → exit 0";
        shown = "Fixed.\nChanged: calc.py\nVerified: make test → exit 0\nDeferred: not stated";
    }
    SECTION("an answer without any stays an answer") {
        said = "It keeps x in the range.";
        shown = said;
    }
    rig.model.push(say(std::string(said)));
    rig.judge_model.push(say(verdict_json(true)));
    const auto result = drive_with_judge(rig, "goal");
    CHECK(result.status == RunResult::Status::met);
    CHECK(result.report == shown);
    CHECK(rig.model.requests().size() == 1); // no second turn, so no tool call either
}

TEST_CASE("run: what a claim lacks is proof, and the judge asks for it", "[agent][judge]") {
    Rig rig;
    rig.model.push(say("Fixed, all tests pass.\nChanged: calc.py\nVerified: make test"));
    rig.judge_model.push(say(verdict_json(false, {"run make test and show its exit code"})));
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict_json(true)));
    CHECK(drive_with_judge(rig, "goal").status == RunResult::Status::met);
    const auto turns = rig.model.requests();
    REQUIRE(turns.size() == 2);
    CHECK(last_text(turns[1]).contains("run make test and show its exit code"));
    CHECK_FALSE(last_text(turns[1]).contains("section"));
}

TEST_CASE("report: only a report gets the sections it lacks", "[agent]") {
    for (const auto* answer : {"Set PORT first.\nNext: run npm start",
                               "Use the header `Last-Changed:` for that.",
                               "It keeps x in the range."}) {
        CHECK(with_all_sections(answer) == answer);
    }
    const std::string bold =
        "Fixed.\n**Changed**: a\n**Verified:** b\n## Deferred\nnone\n- Next: c";
    CHECK(with_all_sections(bold) == bold);
    CHECK(with_all_sections("Changed: a\nVerified: b") ==
          "Changed: a\nVerified: b\nDeferred: not stated");
    CHECK(with_all_sections(" \n") == "Done; the model wrote no report.");
}

TEST_CASE("report: it is recognised however it is laid out", "[agent]") {
    for (const auto* report : {"1. Changed: a\n2. **Verified:** b",
                               "Done. Changed: a. Verified: b.",
                               "✅ Changed: a\n• Verified: b",
                               "| **Changed:** | a |\n| **Verified:** | b |",
                               "## Changed\r\na\r\n## Verified\r\nb",
                               "```\nChanged:   a\nVerified:  b\n```"}) {
        INFO(report);
        CHECK(is_final_report(report));
    }
    for (const auto* other : {"I Changed the file and Verified it.",
                              "Last-Changed: today\nUnVerified: yes",
                              "Changed the parser.\nVerified by hand."}) {
        INFO(other);
        CHECK_FALSE(is_final_report(other));
    }
}

TEST_CASE("report: what changed and what proves it make a text the report", "[agent]") {
    CHECK(is_final_report(kReport));
    CHECK(is_final_report("Changed: a\nVerified: b")); // a server it left running may go on
    CHECK_FALSE(is_final_report("Waiting for the suite.\nNext: report its result"));
}

TEST_CASE("run: a judge that never gives a verdict defers the run with the reason",
          "[agent][judge]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond(
        [](const auto&) { return FakeProvider::Reply(say("looks good to me")); });
    auto result = drive_with_judge(rig, "goal");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(result.report.contains("the judge gave no verdict (no JSON object"));
}

TEST_CASE("done_when: where nobody judges it records nothing and says so", "[agent][judge]") {
    Goal goal("a message");
    const auto tool = done_when_tool(goal, /*judged=*/false);
    CHECK(tool.def.description == done_when_tool(goal).def.description); // one tool block for both
    const auto out = run_co(
        [](const LocalTool& t) -> asio::awaitable<CallOutcome> {
            co_return co_await t.run(call("d", "done_when", {{"items", boost::json::array{"x"}}}),
                                     CallContext{});
        },
        tool);
    CHECK(out.result.is_error);
    CHECK_FALSE(out.malformed);
    CHECK(out.result.content.starts_with("not recorded: no judge reads this."));
    CHECK(goal.pins().done_when.empty());
}

TEST_CASE("run: done_when rejects a malformed list", "[agent][judge]") {
    Goal goal("g");
    auto tool = done_when_tool(goal);
    auto out = run_co(
        [](LocalTool& t) -> asio::awaitable<std::vector<CallOutcome>> {
            std::vector<CallOutcome> v;
            v.push_back(
                co_await t.run(call("1", "done_when", {{"items", 3}}), CallContext{"main", {}}));
            v.push_back(co_await t.run(call("2", "done_when", {{"items", boost::json::array{1}}}),
                                       CallContext{"main", {}}));
            v.push_back(
                co_await t.run(call("3", "done_when", {{"items", boost::json::array{"a", "b"}}}),
                               CallContext{"main", {}}));
            co_return v;
        },
        tool);
    CHECK(out[0].result.is_error);
    CHECK(out[1].result.is_error);
    CHECK(out[2].result.content == "recorded 2 items");
    CHECK(goal.pins().done_when == std::vector<std::string>{"a", "b"});
}

TEST_CASE("run: without a judge it is one plain run", "[agent][judge]") {
    Rig rig;
    rig.model.push(say("hi"));
    auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"m"};
            Agent agent(ex2, spec, r.services());
            co_return co_await drive(agent, r.goal, "hello", nullptr, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::done);
    CHECK(result.report == "hi");
}

TEST_CASE("run: Esc while the judge stream stalls ends the drive as cancelled", "[agent][judge]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push_hang(); // a stalled judge stream: only Esc ends it
    auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            Agent agent(ex2, spec, r.services());
            asio::steady_timer esc(ex2);
            esc.expires_after(std::chrono::milliseconds(100));
            esc.async_wait([&agent](auto) { agent.cancel(); });
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            co_return co_await drive(agent, r.goal, "go", &judging, r.observer);
        }(ex, rig);
    });
    CHECK(result.status == RunResult::Status::cancelled);
}

TEST_CASE("run: a judge whose verdict cannot be read is told why, and that once",
          "[agent][judge]") {
    constexpr std::string_view kBroken = R"({"verdict": "met" "gaps": []})";
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond([&](const lol::provider::Request& asked) {
        return FakeProvider::Reply(
            say(asked.messages.size() == 1 ? std::string(kBroken) : verdict_json(true)));
    });
    const auto result = drive_with_judge(rig, "goal");
    CHECK(result.status == RunResult::Status::met);
    const auto asked = rig.judge_model.requests();
    REQUIRE(asked.size() == 2);
    REQUIRE(asked[1].messages.size() == 3);
    CHECK(lol::provider::text_of(asked[1].messages[0]) ==
          lol::provider::text_of(asked[0].messages[0]));
    CHECK(asked[1].messages[1].role == lol::provider::Role::assistant);
    CHECK(lol::provider::text_of(asked[1].messages[1]) == kBroken);
    CHECK(last_text(asked[1]).contains("could not be read"));
    CHECK(last_text(asked[1]).contains("\"gaps\": []}"));

    // Another question is asked as if nothing had been.
    FakeProvider model;
    model.push(say(std::string(kBroken)));
    model.push(say(verdict_json(true)));
    run_co(
        [](FakeProvider& m) -> asio::awaitable<void> {
            Judge judge(m, "judge-model", std::string(kJudgePrompt));
            // Not inside CHECK: it names its expression twice, and GCC 14 awaits it each time.
            const auto broken = co_await judge.judge("goal", {"tests pass"}, Evidence{});
            CHECK_FALSE(broken);
            const auto another = co_await judge.judge("another", {"tests pass"}, Evidence{});
            CHECK(another);
        },
        model);
    CHECK(model.requests().back().messages.size() == 1);
}

TEST_CASE("judge: a verdict cut at max_tokens or failed is no verdict", "[agent][judge]") {
    for (auto stop : {lol::provider::StopReason::max_tokens, lol::provider::StopReason::error}) {
        FakeProvider model;
        auto reply = say(verdict_json(true));
        reply.stop = stop;
        model.push(reply);
        auto v = run_co(
            [](FakeProvider& m) -> asio::awaitable<std::expected<Verdict, Failure>> {
                Judge judge(m, "judge-model", std::string(kJudgePrompt));
                co_return co_await judge.judge("goal", {"tests pass"}, Evidence{});
            },
            model);
        REQUIRE_FALSE(v);
        CHECK(v.error().message.starts_with("judge reply ended with"));
        CHECK(v.error().cause == (stop == lol::provider::StopReason::error
                                      ? Failure::Cause::provider
                                      : Failure::Cause::other));
    }
}

TEST_CASE("judge: a one-shot request asks for no cache and carries the session as `judge`",
          "[agent][judge]") {
    FakeProvider model;
    model.push(say(verdict_json(true)));
    auto verdict = run_async([&](auto) {
        return [](FakeProvider& m) -> asio::awaitable<std::expected<Verdict, Failure>> {
            Judge judge(m, "judge-model", std::string(kJudgePrompt));
            judge.set_session("5ec2e7");
            co_return co_await judge.judge("goal", {}, Evidence{});
        }(model);
    });
    REQUIRE(verdict);
    const auto reqs = model.requests();
    REQUIRE(reqs.size() == 1);
    CHECK_FALSE(reqs[0].cache);
    CHECK(reqs[0].agent == "judge");
    CHECK(reqs[0].session_secret == "5ec2e7");
}

TEST_CASE("judge: a judge list stands in, in order, when the first fails before any output",
          "[agent][judge][staff]") {
    FakeProvider model;
    model.push(FakeProvider::Reply(std::unexpected(fake_error(429, "slow down"))));
    model.push(say(verdict_json(true)));
    auto verdict = run_async([&](auto) {
        return [](FakeProvider& m) -> asio::awaitable<std::expected<Verdict, Failure>> {
            Judge judge(
                m,
                [] { return std::vector<std::string>{"judge-a", "judge-b"}; },
                std::string(kJudgePrompt));
            co_return co_await judge.judge("goal", {}, Evidence{});
        }(model);
    });
    REQUIRE(verdict);
    const auto reqs = model.requests();
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[0].model == "judge-a");
    CHECK(reqs[1].model == "judge-b");
}

TEST_CASE("judge: a request the first model breaks on is asked on, whatever the next one lacks",
          "[agent][judge]") {
    // Failure first: the second model's refused key was the answer, and the run ended unproven.
    const int status = GENERATE(400, 401, 402, 404);
    CAPTURE(status);
    FakeProvider model;
    std::vector<std::string> asked;
    model.respond([&](const auto& req) -> FakeProvider::Reply {
        asked.push_back(req.model + (req.ask_on ? " on" : ""));
        if (req.ask_on) {
            return say(verdict_json(true));
        }
        auto error = fake_error(req.model == "judge-a" ? 500 : status, "no");
        error.only_this = req.model == "judge-a";
        return std::unexpected(std::move(error));
    });
    const auto verdict = run_co(
        [](FakeProvider& m) -> asio::awaitable<std::expected<Verdict, Failure>> {
            Judge judge(
                m,
                [] { return std::vector<std::string>{"judge-a", "judge-b"}; },
                std::string(kJudgePrompt));
            co_return co_await judge.judge("goal", {"tests pass"}, Evidence{});
        },
        model);
    REQUIRE(verdict);
    CHECK(verdict->met);
    CHECK(asked == std::vector<std::string>{"judge-a", "judge-b", "judge-a on"});
}

namespace {

std::expected<Verdict, Failure> judged_by_two(Model& model) {
    return run_co(
        [](Model& m) -> asio::awaitable<std::expected<Verdict, Failure>> {
            Judge judge(
                m,
                [] { return std::vector<std::string>{"judge-a", "judge-b"}; },
                std::string(kJudgePrompt));
            co_return co_await judge.judge("goal", {"tests pass"}, Evidence{});
        },
        model);
}

} // namespace

TEST_CASE("judge: the judge that broke on the request is the one asked on, with its own limit",
          "[agent][judge]") {
    // Failure first: the first of the list was, and its refused key left the run unproven.
    const int status = GENERATE(401, 402, 404, 503);
    const auto [of_a, of_b] =
        GENERATE(table<std::int64_t, std::int64_t>({{12'000, 8'000}, {4'000, 12'000}}));
    CAPTURE(status, of_a, of_b);
    FakeProvider model;
    model.known_of["judge-a"].max_output = of_a;
    model.known_of["judge-b"].max_output = of_b;
    model.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.ask_on && req.model == "judge-b") {
            return say(verdict_json(true));
        }
        auto error = fake_error(req.model == "judge-a" ? status : 500, "no");
        error.only_this = req.model == "judge-b";
        return std::unexpected(std::move(error));
    });
    const auto verdict = judged_by_two(model);
    const auto asked = model.requests();
    REQUIRE(asked.size() == 3);
    CHECK(asked[0].model == "judge-a");
    CHECK(asked[0].max_tokens == of_a);
    CHECK(asked[1].model == "judge-b");
    CHECK(asked[1].max_tokens == of_b); // the first request to it too
    CHECK(asked[2].model == "judge-b");
    CHECK(asked[2].max_tokens == of_b);
    REQUIRE(verdict);
    CHECK(verdict->met);
}

TEST_CASE("judge: one that is down may be back, whatever the next one's key is", "[agent][judge]") {
    // Failure first: a refused key ends the asking, and it was not that judge's key.
    FakeProvider model;
    model.respond([](const auto& req) -> FakeProvider::Reply {
        return std::unexpected(fake_error(req.model == "judge-a" ? 503 : 401, "no"));
    });
    const auto verdict = judged_by_two(model);
    REQUIRE_FALSE(verdict);
    CHECK(verdict.error().cause == Failure::Cause::provider);
    CHECK(verdict.error().message.contains("503"));
    CHECK(verdict.error().message.contains("401"));
}

TEST_CASE("judge: in a list, what a person can put right counts wherever it stands",
          "[agent][judge]") {
    // Failure first: 401 then 404 kept the run, 404 then 401 ended it.
    const auto [first, second] = GENERATE(
        table<int, int>({{401, 404}, {404, 401}, {404, 402}, {500, 401}})); // 500: this one alone
    CAPTURE(first, second);
    FakeProvider model;
    model.respond([&](const auto& req) -> FakeProvider::Reply {
        auto error = fake_error(req.model == "judge-a" ? first : second, "no");
        error.only_this = error.status == 500;
        return std::unexpected(std::move(error));
    });
    const auto verdict = judged_by_two(model);
    REQUIRE_FALSE(verdict);
    CHECK(verdict.error().cause == Failure::Cause::human);
    CHECK(verdict.error().message.contains(std::to_string(first)));
    CHECK(verdict.error().message.contains(std::to_string(second)));
}

TEST_CASE("judge: a key that can be put right in this lol counts before what takes a new one",
          "[agent][judge]") {
    // Failure first: with the variable of the first not set, the refused key of the second was not
    // looked at, and the user was sent to start lol again.
    const std::string refused = GENERATE("judge-a", "judge-b");
    CAPTURE(refused);
    FakeProvider model;
    model.respond([&](const auto& req) -> FakeProvider::Reply {
        if (req.model == refused) {
            return std::unexpected(fake_error(401, "no"));
        }
        return std::unexpected(lol::provider::Error{.kind = lol::provider::ErrorKind::unset,
                                                    .message = "$KEY is not set"});
    });
    const auto verdict = judged_by_two(model);
    REQUIRE_FALSE(verdict);
    CHECK(verdict.error().cause == Failure::Cause::human);
    CHECK(verdict.error().message.contains("$KEY is not set"));
}

TEST_CASE("judge: a key that cannot be read is a person's to put right, and the next one is asked",
          "[agent][judge]") {
    // Failure first: five tries for a variable that is not set, then the run was over; and the
    // second of the list, whose key works, was never asked.
    using lol::provider::ErrorKind;
    const bool next_works = GENERATE(false, true);
    // An export after its start never reaches a lol: it has to start again.
    const auto [kind, cause] = GENERATE(table<ErrorKind, Failure::Cause>(
        {{ErrorKind::unset, Failure::Cause::machine}, {ErrorKind::key, Failure::Cause::human}}));
    CAPTURE(next_works, cause);
    FakeProvider model;
    model.respond([&](const auto& req) -> FakeProvider::Reply {
        if (next_works && req.model == "judge-b") {
            return say(verdict_json(true));
        }
        return std::unexpected(lol::provider::Error{.kind = kind, .message = "no key"});
    });
    const auto verdict = judged_by_two(model);
    CHECK(verdict.has_value() == next_works);
    if (!verdict) {
        CHECK(verdict.error().cause == cause);
        CHECK(verdict.error().message.contains("no key"));
    }
}

TEST_CASE("run: a line the user typed mid-run reaches the judge, below the goal it wins over",
          "[agent][judge]") {
    Rig rig;
    const auto inbox = std::make_shared<Mailbox>();
    rig.tools.add("note", [&](const auto& c, const auto&) {
        inbox->post(Mail{.from = "user", .text = "no PR, just commit"});
        inbox->post(Mail{.from = "user", .text = std::format("refuse {} alone", kPemBegin)});
        inbox->post(Mail{.from = "user", .text = "and run TestParsePKCS8PrivateKey"});
        return ok(c, "noted");
    });
    rig.model.push(calls({call("n1", "note", {})}));
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.push(say(verdict_json(true)));
    const auto result = run_async([&](auto ex) {
        return [](auto ex2, Rig& r, std::shared_ptr<Mailbox> box) -> asio::awaitable<RunResult> {
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.waits_for_commands = false;
            auto services = r.services();
            services.inbox = std::move(box);
            Agent agent(ex2, spec, services);
            Judge judge(r.judge_model, "judge-model", std::string(kJudgePrompt));
            EvidenceCollector ev(r.shell, r.dir.path(), "abc123");
            Judging judging{judge, ev, r.commands};
            judging.judge_backoff = std::chrono::milliseconds{1};
            co_return co_await drive(agent, r.goal, "make the tests pass", &judging, r.observer);
        }(ex, rig, inbox);
    });
    CHECK(result.status == RunResult::Status::met);
    REQUIRE(rig.judge_model.requests().size() == 1);
    const auto asked = last_text(rig.judge_model.requests()[0]);
    const auto line_at = asked.find("no PR, just commit");
    REQUIRE(line_at != std::string::npos);
    CHECK(line_at < asked.find("ITEMS=")); // in the goal block, not lost in the evidence
    // The goal first: a list in front of it would read as the goal.
    CHECK(
        asked.contains("GOAL=make the tests pass\n\nThe user added while it ran (the newest last; "
                       "these win over the goal where they differ):\n- no PR, just commit\n"
                       // each scrubbed by itself: no line takes the next one for a key's body
                       "- refuse «the header of a private key» alone\n"
                       "- and run TestParsePKCS8PrivateKey\n"));
}

TEST_CASE("run: a judge that never says `progress` cannot keep a flailing run going",
          "[agent][judge][e2e]") {
    for (const bool says_true : {false, true}) {
        INFO("judge says progress: " << says_true);
        Rig rig;
        rig.judge_model.respond([says_true](const auto&) {
            return FakeProvider::Reply(
                say(says_true ? R"({"verdict":"not_met","gaps":["bug remains"],"progress":true})"
                              : R"({"verdict":"not_met","gaps":["bug remains"]})"));
        });
        for (int i = 0; i < 12; ++i) { // each round edits something new: a new fact each time
            rig.model.push(calls({call(std::format("b{}", i),
                                       "bash",
                                       {{"command", std::format("echo idea {} > f{}", i, i)}})}));
            rig.model.push(say(std::format(
                "Tried idea {}.\nChanged: f{}\nVerified: none\nDeferred: none\nNext: retry",
                i,
                i)));
        }
        auto result = drive_with_judge(rig, "fix the bug");
        CHECK(result.status == RunResult::Status::deferred);
        CHECK(rig.judge_model.requests().size() <= 8);
    }
}

TEST_CASE("run: a judge refused for payment or a key is asked once, not five times",
          "[agent][judge]") {
    Rig rig;
    rig.model.push(say(std::string(kReport)));
    rig.judge_model.respond([](const auto&) {
        return FakeProvider::Reply(std::unexpected(fake_error(402, "out of credits")));
    });
    const auto result = drive_with_judge(rig, "goal");
    CHECK(result.status == RunResult::Status::deferred);
    CHECK(rig.judge_model.requests().size() == 1);
    CHECK(result.report.contains("402"));
}
