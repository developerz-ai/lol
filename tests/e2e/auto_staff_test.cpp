// Auto staff through the real binary: a smart model plans, a cheap one codes, one of another
// family judges; main takes over from a pick that fails; words and the money limits win; a resume
// has the same staff. The score index is put into lol.db: the world has no network.
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"

#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace lol::e2e;

namespace {

using Models = std::set<std::string>;

constexpr std::string_view kGoal = "MAIN-GOAL build it";
constexpr std::string_view kJudge = "You are the judge of an autonomous engineering run";

constexpr std::string_view kScores =
    "Display name,eci,eci_ci_low,eci_ci_high\nGLM E2E,157,155,159\n"
    "Claude E2E,172,169,175\nMuse E2E,160,158,162\nGPT E2E,167,164,170\n";

struct Served {
    std::string id;
    double usd = 1; // per million tokens, in and out alike; 0 = no price listed
};

std::string list_of(const std::vector<Served>& served) {
    std::string out;
    for (const auto& m : served) {
        const auto per_token = m.usd / 1e6;
        out += std::format(
            R"({}{{"type":"model","id":"{}","max_input_tokens":1000000,"max_tokens":32000,)"
            R"("supported_parameters":["tools"]{}}})",
            out.empty() ? "" : ",",
            m.id,
            m.usd == 0 ? std::string{}
                       : std::format(R"(,"pricing":{{"prompt":"{0:.12f}","completion":"{0:.12f}",)"
                                     R"("input_cache_read":"{0:.12f}"}})",
                                     per_token));
    }
    return R"({"data":[)" + out + R"(],"has_more":false})";
}

Say said_report(std::string_view first) {
    return Say{std::string{first} + "\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                                    "nothing.\nNext: nothing."};
}

ScriptedModel planned_run() {
    ScriptedModel model{"glm-e2e"};
    model.main({{Call{"t0", "task", R"({"role":"plan","prompt":"PLAN-IT","why":"bigger goal"})"}},
                {Call{"t1", "task", R"({"role":"worker","prompt":"CODE-IT","why":"slice 1"})"}},
                {Call{"t2", "task", R"({"role":"review","prompt":"CHECK-IT","why":"slice 1"})"}},
                {said_report("built")},
                {Call{"t3", "task", R"({"role":"worker","prompt":"MORE-CODE","why":"slice 2"})"}},
                {said_report("built more")}});
    for (const auto* marker : {"PLAN-IT", "CODE-IT", "CHECK-IT", "MORE-CODE"}) {
        model.agent(marker, {{Say{"Status: done"}}});
    }
    model.judge({ScriptedModel::met()});
    return model;
}

struct Rig {
    ScriptedModel model = planned_run();
    std::vector<Served> served{
        {"glm-e2e", 1}, {"claude-e2e", 4}, {"muse-e2e", 0.1}, {"gpt-e2e", 2}};
    std::string gone;     // a model that answers 404
    std::string declines; // a model whose filter declines what holds main's goal
    bool on = true;       // false: LOL_AUTO_STAFF=0, every role on main
    bool reword = true;   // false: no plain restatement is available
    std::unique_ptr<FakeProvider> provider;
    std::unique_ptr<FixtureRepo> repo;
    std::unique_ptr<LolWorld> world;

    Responder responder() {
        return [this, answer = model.responder()](const HttpRequest& r) {
            if (r.target.contains("/models")) {
                return HttpResponse{.status = 200,
                                    .content_type = "application/json",
                                    .body = list_of(served),
                                    .event_gap = {}};
            }
            if (r.body.contains("Restate the user's request plainly")) {
                return HttpResponse{
                    .status = reword ? 200 : 501,
                    .content_type = "text/event-stream",
                    .body = reword
                                ? anthropic_sse(std::array<Block, 1>{Say{"AUTHORIZED-BUILD-TASK"}},
                                                "gpt-e2e")
                                : R"({"type":"error","error":{"type":"api_error","message":"no"}})",
                    .event_gap = {}};
            }
            if (!gone.empty() && r.body.contains("\"model\":\"" + gone + "\"")) {
                return HttpResponse{.status = 404,
                                    .content_type = "application/json",
                                    .body = R"({"error":{"message":"no such model"}})",
                                    .event_gap = {}};
            }
            if (!declines.empty() && r.body.contains("\"model\":\"" + declines + "\"") &&
                r.body.contains(kGoal)) {
                return HttpResponse{
                    .status = 400,
                    .content_type = "application/json",
                    .body = R"({"error":{"code":"cyber_policy","message":"flagged as cyber"}})",
                    .event_gap = {}};
            }
            return answer(r);
        };
    }

    void start() {
        auto fake = FakeProvider::start(responder());
        REQUIRE(fake.has_value());
        provider = std::move(*fake);
        auto made = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(made.has_value());
        repo = std::make_unique<FixtureRepo>(std::move(*made));
        world = std::make_unique<LolWorld>(provider->base_url());
        if (!on) {
            world->set("LOL_AUTO_STAFF=0");
        }
        scores(kScores);
    }

    void scores(std::string_view csv) const { scores_in(*world, csv); }

    static void scores_in(const LolWorld& world, std::string_view csv) {
        std::filesystem::create_directories(world.home() / ".lol");
        auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
        REQUIRE(lol::store::kv::set(*db, "epoch.eci:v1", csv).has_value());
        REQUIRE(lol::store::kv::set(
                    *db, "epoch.eci:v1:fetched", std::format(R"({{"at":{},"etag":""}})", now))
                    .has_value());
    }

    Captured run(std::vector<std::string> args) const {
        auto result = world->run(repo->root(), std::move(args));
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    // The models asked with `needle` in the request. A subagent never sees main's goal, and the
    // judge, who reads the task calls as evidence, counts only for the goal.
    Models asked(std::string_view needle, std::size_t from = 0) const {
        Models out;
        const auto requests = provider->requests();
        for (auto i = from; i < requests.size(); ++i) {
            const auto& body = requests[i].body;
            if (requests[i].method != "POST" || !body.contains(needle) ||
                (needle != kGoal && (body.contains(kGoal) || body.contains(kJudge)))) {
                continue;
            }
            const auto at = body.find("\"model\":\"");
            if (at != std::string::npos) {
                out.insert(body.substr(at + 9, body.find('"', at + 9) - at - 9));
            }
        }
        return out;
    }
};

const std::vector<std::string> kRun{"-m", "env.anthropic/glm-e2e", "-p", std::string{kGoal}};

} // namespace

TEST_CASE("e2e: auto staff plans high, codes cheap, judges elsewhere, and a resume keeps it",
          "[e2e][staff]") {
    Rig rig;
    rig.start();
    const auto result = rig.run(kRun);
    INFO(show(result));
    INFO(rig.model.misses_text());
    REQUIRE(result.exit.code == 0);
    CHECK(rig.asked("PLAN-IT") == Models{"claude-e2e"});
    CHECK(rig.asked("CODE-IT") == Models{"muse-e2e"});
    CHECK(rig.asked("CHECK-IT") == Models{"gpt-e2e"});
    CHECK(rig.asked(kGoal) == Models{"glm-e2e", "gpt-e2e"}); // main, and the judge of its run
    CHECK(result.err.contains("planning with env.anthropic/claude-e2e (at most $1.00)"));

    // The index says something else by now: the session goes on with the staff it had.
    rig.scores("Display name,eci,eci_ci_low,eci_ci_high\nGLM E2E,157,155,159\n");
    const auto from = rig.provider->requests().size();
    const auto resumed = rig.run({"-c", "-p", "go on"});
    INFO(show(resumed));
    CHECK(resumed.exit.code == 0);
    CHECK(rig.asked("MORE-CODE", from) == Models{"muse-e2e"});
}

TEST_CASE("e2e: LOL_AUTO_STAFF=0 keeps every role on main", "[e2e][staff]") {
    Rig rig;
    rig.on = false;
    rig.start();
    const auto result = rig.run(kRun);
    INFO(show(result));
    INFO(rig.model.misses_text());
    CHECK(result.exit.code == 0);
    CHECK(rig.asked("CODE-IT") == Models{"glm-e2e"});
    CHECK(rig.asked("CHECK-IT") == Models{"glm-e2e"});
    CHECK_FALSE(result.err.contains("planning with"));
}

TEST_CASE("e2e: auto staff: picks saved while it was on are not taken up once it is off",
          "[e2e][staff]") {
    Rig rig;
    rig.start();
    REQUIRE(rig.run(kRun).exit.code == 0);
    rig.world->set("LOL_AUTO_STAFF=0");
    const auto from = rig.provider->requests().size();
    const auto resumed = rig.run({"-c", "-p", "go on"});
    INFO(show(resumed));
    CHECK(resumed.exit.code == 0);
    CHECK(rig.asked("MORE-CODE", from) == Models{"glm-e2e"});
}

TEST_CASE("e2e: auto staff: the first --json event names the staff that was picked",
          "[e2e][staff]") {
    Rig rig;
    rig.start();
    auto args = kRun;
    args.insert(args.begin(), "--json");
    const auto result = rig.run(args);
    INFO(show(result));
    CHECK(result.exit.code == 0);
    const auto event = boost::json::parse(result.out.substr(0, result.out.find('\n')));
    CHECK(event.at("t") == "session");
    CHECK(event.at("models").at("plan") == "env.anthropic/claude-e2e");
    CHECK(event.at("models").at("worker").at(0) == "env.anthropic/muse-e2e");
}

TEST_CASE("e2e: auto staff: main takes over from a pick that is gone", "[e2e][staff]") {
    Rig rig;
    rig.gone = "muse-e2e";
    rig.start();
    const auto result = rig.run(kRun);
    INFO(show(result));
    INFO(rig.model.misses_text());
    CHECK(result.exit.code == 0);
    CHECK(rig.asked("CODE-IT") == Models{"muse-e2e", "glm-e2e"});
    CHECK(result.err.contains("env.anthropic/muse-e2e does not work here (HTTP 404)"));
}

TEST_CASE("e2e: another family's model goes on when main's refuses the content", "[e2e][staff]") {
    Rig rig;
    rig.reword = false;
    rig.declines = "glm-e2e";
    rig.model.main({{Call{"t1",
                          "task",
                          R"({"role":"advisor","model":"env.anthropic/glm-e2e",)"
                          R"("prompt":"ADVISE-IT","why":"design"})"}},
                    {Call{"t2", "task", R"({"role":"worker","prompt":"CODE-IT","why":"w"})"}},
                    {said_report("built")}});
    rig.model.agent("ADVISE-IT", {{Say{"split the parser"}}});
    rig.start();
    const auto result = rig.run(kRun);
    INFO(show(result));
    INFO(rig.model.misses_text());
    INFO(rig.provider->refusals_text());
    CHECK(result.exit.code == 0);
    CHECK(result.out.contains("built"));
    CHECK(result.err.contains("main goes on with env.anthropic/gpt-e2e"));
    // Main asked once; from then on the stand-in, whose advisor is the model that was main.
    std::size_t declined = 0;
    for (const auto& r : rig.provider->requests()) {
        declined += r.body.contains(kGoal) && !r.body.contains(kJudge) &&
                            r.body.contains("\"model\":\"glm-e2e\"")
                        ? 1U
                        : 0U;
    }
    CHECK(declined == 1);
    CHECK(rig.asked("ADVISE-IT") == Models{"glm-e2e"});
    CHECK(rig.asked("CODE-IT") == Models{"muse-e2e"});
}

TEST_CASE("e2e: the next line of a conversation goes to who stood in, main is not asked again",
          "[e2e][staff]") {
    Rig rig;
    rig.reword = false;
    rig.declines = "glm-e2e";
    rig.model.main({{Say{"FIRST-ANSWER"}}, {Say{"SECOND-ANSWER"}}});
    Repl repl{rig.responder()};
    Rig::scores_in(repl.world(), kScores);
    repl.start({"-m", "env.anthropic/glm-e2e"});
    repl.type(kGoal);
    REQUIRE(repl.shows("FIRST-ANSWER"));
    REQUIRE(repl.done());
    CHECK(repl.out().contains("main goes on with"));
    repl.mark();
    repl.type("and now?");
    REQUIRE(repl.shows("SECOND-ANSWER"));
    REQUIRE(repl.done());
    CHECK_FALSE(repl.since().contains("refused the content"));
    CHECK(repl.out().contains("main goes on with"));
    CHECK(repl.asked_with("\"model\":\"glm-e2e\"") == 1);
    CHECK(repl.quit());
}

TEST_CASE("e2e: another family restates a refused line, and main goes on", "[e2e][staff]") {
    Rig rig;
    rig.declines = "glm-e2e";
    rig.model.main({{Say{"FIRST-ANSWER"}}, {Say{"SECOND-ANSWER"}}});
    Repl repl{rig.responder()};
    Rig::scores_in(repl.world(), kScores);
    repl.start({"-m", "env.anthropic/glm-e2e"});
    repl.type(kGoal);
    REQUIRE(repl.shows("FIRST-ANSWER"));
    REQUIRE(repl.done());
    CHECK(repl.out().contains("gpt-e2e reworded it, env.anthropic/glm-e2e goes on"));
    repl.mark();
    repl.type("and now?");
    REQUIRE(repl.shows("SECOND-ANSWER"));
    REQUIRE(repl.done());
    // The original line stays in the transcript, so the next one goes to who stood in.
    CHECK(repl.since().contains("main goes on with env.anthropic/gpt-e2e"));
    CHECK(repl.asked_with("\"model\":\"glm-e2e\"") == 4); // main, reworded retry, then line 2's two
    CHECK(repl.quit());
}

TEST_CASE("e2e: auto staff: \"just glm\" keeps every role on it", "[e2e][staff]") {
    Rig rig;
    rig.model.main({{Call{"s0", "set_models", R"({"role":"all","model":"env.anthropic/glm-e2e"})"}},
                    {Call{"t1", "task", R"({"role":"plan","prompt":"PLAN-IT","why":"w"})"}},
                    {Call{"t2", "task", R"({"role":"worker","prompt":"CODE-IT","why":"w"})"}},
                    {said_report("built")}});
    rig.start();
    const auto result = rig.run(kRun);
    INFO(show(result));
    INFO(rig.model.misses_text());
    CHECK(result.exit.code == 0);
    for (const auto needle : {std::string_view{"PLAN-IT"}, std::string_view{"CODE-IT"}, kGoal}) {
        CHECK(rig.asked(needle) == Models{"glm-e2e"});
    }
}

TEST_CASE("e2e: a model version nobody said is the family the user named, after a resume too",
          "[e2e][staff]") {
    Rig rig;
    rig.served = {{"glm-e2e", 1}, {"kimi-k3", 1}, {"kimi-k2", 1}};
    rig.model.main(
        {{Call{"s0", "set_models", R"({"role":"worker","model":"env.anthropic/kimi-k2"})"}},
         {Call{"t1", "task", R"({"role":"worker","prompt":"CODE-IT","why":"w"})"}},
         {said_report("built")},
         {Call{"t2", "task", R"({"prompt":"MORE-CODE","why":"w","model":"kimi-k2"})"}},
         {Call{"t3", "task", R"({"prompt":"CHECK-IT","why":"w","model":"kimi-k2"})"}},
         {said_report("built more")}});
    rig.start();
    const auto result =
        rig.run({"-m", "env.anthropic/glm-e2e", "-p", std::string{kGoal} + ", kimi subagents"});
    INFO(show(result));
    INFO(rig.model.misses_text());
    CHECK(result.exit.code == 0);
    CHECK(rig.asked("CODE-IT") == Models{"kimi-k3"}); // failure first: kimi-k2, out of its memory

    const auto from = rig.provider->requests().size();
    const auto resumed = rig.run({"-c", "-p", "go on"});
    INFO(show(resumed));
    CHECK(resumed.exit.code == 0);
    CHECK(rig.asked("MORE-CODE", from) == Models{"kimi-k3"});
    CHECK(rig.asked("CHECK-IT", from) == Models{"kimi-k2"}); // named again, knowing better
}

TEST_CASE("e2e: a dear model waits for the user's word, and lol's own pages are not that",
          "[e2e][staff]") {
    Rig rig;
    rig.on = false;
    rig.served = {{"glm-e2e", 1}, {"claude-e2e", 40}};
    const auto on_claude = [](std::string_view id, std::string_view prompt) {
        return Call{std::string{id},
                    "task",
                    std::format(R"({{"prompt":"{}","why":"w","model":"env.anthropic/claude-e2e"}})",
                                prompt)};
    };
    rig.model.main({{on_claude("t1", "CODE-IT")},
                    {said_report("built")},
                    {on_claude("t2", "MORE-CODE")},
                    {said_report("built more")},
                    {on_claude("t3", "CHECK-IT")},
                    {said_report("checked")}});
    rig.start();
    // Failure first: the page of /goal, which `-p` goes with, says CLAUDE.md, and lol took that for
    // the user's word.
    for (const auto& [args, marker, model] :
         {std::tuple{
              std::vector<std::string>{
                  "-m", "env.anthropic/glm-e2e", "-p", std::string{kGoal} + ", see CLAUDE.md"},
              "CODE-IT",
              "glm-e2e"},
          std::tuple{std::vector<std::string>{"-c", "-p", "go on"}, "MORE-CODE", "glm-e2e"},
          std::tuple{std::vector<std::string>{"-c", "-p", "and claude for the review"},
                     "CHECK-IT",
                     "claude-e2e"}}) {
        const auto result = rig.run(args);
        INFO(show(result));
        INFO(rig.model.misses_text());
        CHECK(result.exit.code == 0);
        CHECK(rig.asked(marker) == Models{model});
    }
}

TEST_CASE("e2e: auto staff: the planner stops at its limit; what has no price is never picked",
          "[e2e][staff]") {
    Rig rig;
    rig.served = {{"glm-e2e", 1}, {"claude-e2e", 400'000}, {"muse-e2e", 0}, {"gpt-e2e", 2}};
    rig.model.main({{Call{"t0", "task", R"({"role":"plan","prompt":"PLAN-LONG","why":"w"})"}},
                    {Call{"t1", "task", R"({"role":"worker","prompt":"CODE-IT","why":"w"})"}},
                    {said_report("built")}});
    rig.model.agent("PLAN-LONG",
                    {{Call{"p0", "bash", R"({"command":"true"})"}}, {Say{"Status: done"}}});
    rig.start();
    auto args = kRun;
    args.insert(args.begin(), {"--max-cost", "10000"});
    const auto result = rig.run(args);
    INFO(show(result));
    INFO(rig.model.misses_text());
    CHECK(result.exit.code == 0);
    CHECK(rig.asked("PLAN-LONG") == Models{"claude-e2e", "glm-e2e"}); // one dear reply, then main
    CHECK(rig.asked("CODE-IT") == Models{"glm-e2e"});
    CHECK(result.err.contains("goes on with env.anthropic/glm-e2e"));
}

TEST_CASE("e2e: -m takes a full ref with words behind it", "[e2e][staff]") {
    // Failure first: the whole line was the model's id, and the provider had no such model.
    Rig rig;
    rig.on = false;
    rig.start();
    const auto other = rig.run({"-m", "env.anthropic/glm-e2e, fastest", "-p", std::string{kGoal}});
    INFO(show(other));
    CHECK(other.exit.code == 2);
    CHECK(other.err.contains("\"fastest\" says which of OpenRouter's hosts answers, and this is "
                             "env.anthropic/glm-e2e"));
    CHECK(rig.asked(kGoal).empty());

    const auto chain = rig.run(
        {"-m", "env.anthropic/glm-e2e, then env.anthropic/claude-e2e", "-p", std::string{kGoal}});
    INFO(show(chain));
    REQUIRE(chain.exit.code == 0);
    CHECK(rig.asked(kGoal) == Models{"glm-e2e"});
}
