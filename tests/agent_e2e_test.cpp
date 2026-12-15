// GCC 13-16 under -O2 -fsanitize=thread report two false positives in Asio code inlined into
// these tests: -Wnull-dereference in io_context/strand executor comparison, and
// -Wmismatched-new-delete on every awaitable frame (GCC PR 109224), at whichever test coroutine
// the inliner picks. Test code only; the production sources scope theirs per function.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
// /feature end to end with a scripted model, real prompts, a real fixture repo and a real shell:
// a failing test → edit → the test passes → the judge says met → the report has every section.
#include "lol/agent/commands.hpp"
#include "lol/agent/context.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/run.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;

// A tiny edit tool: exact replace, the miss reported (the real one is slice 06's).
lol::provider::ToolResult edit_file(const TempDir& repo, const lol::provider::ToolCall& c) {
    auto path = std::string(c.args.at("path").as_string());
    auto old_text = std::string(c.args.at("old").as_string());
    auto new_text = std::string(c.args.at("new").as_string());
    auto text = repo.read(path);
    auto at = text.find(old_text);
    if (at == std::string::npos) {
        return lol::provider::ToolResult{c.id, "no match for old text in " + path, true};
    }
    text.replace(at, old_text.size(), new_text);
    repo.write(path, text);
    return ok(c, "ok: 1 edits, +1 −1");
}

constexpr std::string_view kReport = "add() now adds: tests green.\n"
                                     "Root cause: calc.sh subtracted instead of adding.\n"
                                     "Changed:   calc.sh\n"
                                     "Verified:  sh test.sh → exit 0\n"
                                     "Decisions: none\n"
                                     "Deferred:  none\n"
                                     "Next:      nothing";

} // namespace

TEST_CASE("e2e: /feature fixes a failing test and the judge says met", "[agent][e2e]") {
    TempDir repo;
    fs::create_directories(repo.path() / ".git");
    repo.write("AGENTS.md", "Gate: sh test.sh");
    repo.write("calc.sh", "echo $(( $1 - $2 ))\n");
    repo.write("test.sh",
               "[ \"$(sh calc.sh 2 3)\" = 5 ] || { echo 'add(2,3) != 5'; exit 1; }\necho ok\n");

    FakeProvider model;
    FakeProvider judge_model;
    FakeTools tools;
    RecordingObserver observer;
    FakeShell harness; // the harness's own probes: git and gh are not in the temp repo
    harness.on("git", 0, "");
    harness.on("command -v gh", 127, "");
    tools.add("bash", [&](const auto& c, const auto&) {
        auto r = run_sh(repo.path(), std::string(c.args.at("command").as_string()));
        return ok(c, std::format("exit={} (1 ms)\n{}", r.exit_code, r.output));
    });
    tools.add(
        "read",
        [&](const auto& c, const auto&) {
            return ok(c, "1: " + repo.read(std::string(c.args.at("path").as_string())));
        },
        true);
    tools.add("edit", [&](const auto& c, const auto&) { return edit_file(repo, c); });

    model.push(
        calls({call("d", "done_when", {{"items", boost::json::array{"sh test.sh exits 0"}}})}));
    model.push(calls({call("b1", "bash", {{"command", "sh test.sh"}})}));
    model.push(calls({call("r1", "read", {{"path", "calc.sh"}})}));
    model.push(
        calls({call("e1", "edit", {{"path", "calc.sh"}, {"old", "$1 - $2"}, {"new", "$1 + $2"}})}));
    model.push(calls({call("b2", "bash", {{"command", "sh test.sh"}})}));
    model.push(say(std::string(kReport)));
    judge_model.respond([](const auto& req) -> FakeProvider::Reply {
        // Only the ledger proves it: kReport claims the same text in its Verified line.
        const bool proven = ledger_has(last_text(req), "[main] sh test.sh → exit 0");
        return say(
            proven
                ? R"({"verdict": "met", "gaps": [], "progress": true})"
                : R"({"verdict": "not_met", "gaps": ["no passing sh test.sh"], "progress": true})");
    });

    auto library = lol::prompt::Library::builtin();
    auto result = run_async([&](auto ex) {
        return [](auto ex2,
                  lol::prompt::Library& lib,
                  TempDir& r,
                  FakeProvider& m,
                  FakeProvider& j,
                  FakeTools& t,
                  RecordingObserver& o,
                  FakeShell& sh) -> asio::awaitable<RunResult> {
            auto project = ProjectContext::discover(imports::find_roots(r.path(), {}), lib);
            auto env = co_await probe_environment(sh, r.path(), "main-model", "main-model");
            auto system = system_prompt(lib, env, project, "tmp/lol");
            REQUIRE(system);
            CHECK(system->find("Gate: sh test.sh") != std::string::npos);
            CHECK(system->find("- verify: ") != std::string::npos);

            auto inv = parse_input("/feature fix add() so test.sh passes", project.commands);
            auto prepared = co_await prepare(inv, lib, project.commands, sh, r.path(), "tmp/lol");
            REQUIRE(prepared);
            CHECK(prepared->judged);
            CHECK(prepared->prompt.find("fix add() so test.sh passes") != std::string::npos);

            Goal goal(prepared->goal);
            CommandLog log;
            ToolSet toolset(t, {done_when_tool(goal)});
            AgentSpec spec;
            spec.models = {"main-model"};
            spec.system = *system;
            Agent agent(ex2,
                        spec,
                        Services{m,
                                 toolset,
                                 o,
                                 r.path(),
                                 r.path() / "tmp/lol",
                                 nullptr,
                                 &log,
                                 nullptr,
                                 nullptr,
                                 &goal.live_pins()});
            auto judge_prompt = lib.get("prompts/judge.md");
            REQUIRE(judge_prompt);
            Judge judge(j, "judge-model", std::string(*judge_prompt));
            EvidenceCollector evidence(
                sh, r.path(), co_await EvidenceCollector::start_commit(sh, r.path()));
            Judging judging{judge, evidence, log};
            co_return co_await drive(agent, goal, prepared->prompt, &judging, o);
        }(ex, library, repo, model, judge_model, tools, observer, harness);
    });

    CHECK(result.status == RunResult::Status::met);
    REQUIRE(result.verdicts.size() == 1);
    CHECK(repo.read("calc.sh") == "echo $(( $1 + $2 ))\n");
    CHECK(run_sh(repo.path(), "sh test.sh").exit_code == 0);
    for (auto section :
         {"Root cause:", "Changed:", "Verified:", "Decisions:", "Deferred:", "Next:"}) {
        CHECK(result.report.find(section) != std::string::npos);
    }
    auto jreq = judge_model.requests().at(0);
    auto judge_text = text_of(jreq.messages.back());
    CHECK(judge_text.find("- sh test.sh exits 0") != std::string::npos);
    CHECK(judge_text.find("- [main] sh test.sh → exit 1") != std::string::npos);
    CHECK(judge_text.find("- [main] sh test.sh → exit 0") != std::string::npos);
    CHECK(model.pending() == 0);
}
