// Two routers, a profile each: main on one, a subagent on the other because the user said so, and
// the levels of thinking a model really has.
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"

#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

// The bodies of what was asked of `provider` with `needle` in it.
std::vector<std::string> asked(const FakeProvider& provider, std::string_view needle) {
    std::vector<std::string> out;
    for (const auto& r : provider.requests()) {
        if (r.method == "POST" && r.body.contains(needle)) {
            out.push_back(r.body);
        }
    }
    return out;
}

// `answer`, with this list of models.
Responder listing(std::string models, Responder answer) {
    return [models = std::move(models), answer = std::move(answer)](const HttpRequest& r) {
        if (r.target.contains("/models")) {
            return HttpResponse{
                .status = 200, .content_type = "application/json", .body = models, .event_gap = {}};
        }
        return answer(r);
    };
}

} // namespace

TEST_CASE("e2e: main on one router, a worker on the other's model when the words say so", "[e2e]") {
    ScriptedModel home{"claude-e2e"};
    home.main(
        {{Call{"t0",
               "task",
               R"({"role":"worker","prompt":"THERE-IT-GOES","why":"slice 1",)"
               R"("model":"gpt from work"})"}},
         {Call{"t1", "task", R"({"role":"worker","prompt":"HERE-IT-STAYS","why":"slice 2"})"}},
         {Say{report("mixed")}}});
    home.agent("HERE-IT-STAYS", {{Say{"Status: done"}}});
    home.judge({ScriptedModel::met()});
    ScriptedModel work{"gpt-e2e"};
    work.agent("THERE-IT-GOES", {{Say{"Status: done"}}});
    const auto at_home = FakeProvider::start(home.responder());
    const auto at_work = FakeProvider::start(work.responder());
    REQUIRE(at_home.has_value());
    REQUIRE(at_work.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*at_home)->base_url()};
    world.set("ANTHROPIC_API_KEY="); // no provider but the two of the config
    world.set("ANTHROPIC_BASE_URL=");
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[home.router]\nurl = \"{}\"\nkey = \"KEY-HOME-0123456789\"\n"
                       "[work.router]\nurl = \"{}\"\nkey = \"KEY-WORK-0123456789\"\n",
                       (*at_home)->base_url(),
                       (*at_work)->base_url());

    const auto ran =
        world.run(repo->root(),
                  {"-m", "home.router/claude-e2e", "-p", "MAIN-GOAL the first on gpt from work"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << home.misses_text() << work.misses_text());
    CHECK(ran->exit.code == 0);
    // Main knows what there is elsewhere, and that it is not for it to choose.
    const auto main = asked(**at_home, "MAIN-GOAL");
    REQUIRE_FALSE(main.empty());
    CHECK(main.front().contains("Other accounts, only for a model the user asks for there"));
    CHECK(main.front().contains("work.router"));
    // The one that was named goes there; the other stays where main is.
    CHECK_FALSE(asked(**at_work, "THERE-IT-GOES").empty());
    CHECK_FALSE(asked(**at_home, "HERE-IT-STAYS").empty());
    CHECK(asked(**at_work, "HERE-IT-STAYS").empty());
    CHECK(asked(**at_work, "MAIN-GOAL").empty());
}

TEST_CASE("e2e: planning with my claude, work with the other router's openrouter hy4 flash",
          "[e2e]") {
    // As somebody types it: picked in /model, the rest said in the goal, one name not quite right.
    ScriptedModel home{"claude-opus-e2e"};
    home.main(
        {{Call{"s0", "set_models", R"({"role":"plan","model":"claude"})"},
          Call{
              "s1", "set_models", R"({"role":"worker","model":"hy5 flash from work openrouter"})"}},
         {Call{
             "s2", "set_models", R"({"role":"worker","model":"work.router/tencent/hy4.1-flash"})"}},
         {Call{"t0", "task", R"({"role":"plan","prompt":"PLAN-IT","why":"the plan"})"}},
         {Call{"t1", "task", R"({"role":"worker","prompt":"CODE-IT","why":"slice 1"})"}},
         {Say{report("planned and built")}}});
    home.agent("PLAN-IT", {{Say{"Status: done"}}});
    home.judge({ScriptedModel::met()});
    ScriptedModel work{"tencent/hy4.1-flash"};
    work.agent("CODE-IT", {{Say{"Status: done"}}});
    const auto row = [](std::string_view id, std::string_view source, std::string_view billing) {
        return std::format(R"({{"id":"{}","owned_by":"{}","billing_class":"{}",)"
                           R"("context_length":400000}})",
                           id,
                           source,
                           billing);
    };
    // The other Claude is newer by its number, and home has the very model that was named.
    const auto at_home = FakeProvider::start(
        listing(std::format(R"({{"data":[{},{},{}]}})",
                            row("claude-opus-e2e", "anthropic-oauth", "subscription"),
                            row("claude-opus-9-9", "anthropic-oauth", "subscription"),
                            row("tencent/hy4-flash", "openrouter", "metered")),
                home.responder()));
    const auto at_work = FakeProvider::start(
        listing(std::format(R"({{"data":[{},{}]}})",
                            row("tencent/hy4.1-flash", "openrouter", "metered"),
                            row("gpt-6.3-astra", "openai-oauth", "subscription")),
                work.responder()));
    REQUIRE(at_home.has_value());
    REQUIRE(at_work.has_value());
    Repl repl{home};
    auto& world = repl.world();
    world.set("ANTHROPIC_API_KEY=");
    world.set("ANTHROPIC_BASE_URL=");
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[work.router]\nurl = \"{}\"\nkey = \"KEY-WORK-0123456789\"\n"
                       "[home.router]\nurl = \"{}\"\nkey = \"KEY-HOME-0123456789\"\n",
                       (*at_work)->base_url(),
                       (*at_home)->base_url());
    repl.start({"-m", "work.router/gpt-6.3-astra"});
    repl.type("/model home claude opus e2e");
    REQUIRE(repl.shows("home.router/claude-opus-e2e · saved as the default"));
    repl.type("/goal bro let's do the planning with my claude, then work with work openrouter hy5 "
              "flash or smth like that");
    REQUIRE(repl.done());
    INFO(home.misses_text() << work.misses_text());
    const auto on = [](std::string_view model) { return std::format(R"("model":"{}")", model); };
    const auto told = asked(**at_home, "near it: work.router/tencent/hy4.1-flash");
    CHECK_FALSE(told.empty()); // what was named is not there: what is, and not home's
    const auto plan = asked(**at_home, "PLAN-IT");
    REQUIRE_FALSE(plan.empty());
    CHECK(std::ranges::all_of(plan,
                              [&](const auto& b) { return b.contains(on("claude-opus-e2e")); }));
    const auto code = asked(**at_work, "CODE-IT");
    REQUIRE_FALSE(code.empty());
    CHECK(std::ranges::all_of(
        code, [&](const auto& b) { return b.contains(on("tencent/hy4.1-flash")); }));
    CHECK(asked(**at_work, "let's do the planning").empty()); // main, judge: all at home
    CHECK(asked(**at_home, on("tencent/hy4-flash")).empty());
    CHECK(repl.quit());
}

TEST_CASE("e2e: /model names the planner when only that role runs elsewhere", "[e2e]") {
    ScriptedModel model{"claude-e2e-one"};
    model.also_lists("claude-e2e-two");
    model.main({{Call{"p0", "set_models", R"({"role":"plan","model":"e2e two","until":"exit"})"}},
                {Say{"PLANNER-MOVED"}}});
    Repl repl{model};
    repl.start();
    repl.type("e2e two plans until I leave");
    REQUIRE(repl.shows("PLANNER-MOVED"));
    REQUIRE(repl.shows("\x1b]2;✓ lol"));
    repl.mark();
    repl.type("/model");
    REQUIRE(repl.shows("claude-e2e-two"));
    repl.esc();
    // Failure first: it said that every role runs on claude-e2e-one.
    CHECK(repl.shows("staff: main claude-e2e-one · plan claude-e2e-two"));
    CHECK(repl.quit());
}

TEST_CASE("e2e: -m <name> and a file's model: stay in the profile in use", "[e2e]") {
    // Failure first: with `lol use work`, `lol -m <a name both have>` ran on the first router of
    // the config; and a role file that says `model: sonnet` sent its work to the other's Claude.
    ScriptedModel model{"gpt-e2e"};
    model.main({{Call{"t0", "task", R"({"role":"checker","prompt":"CHECK-THIS","why":"asked"})"}},
                {Say{report("checked")}}});
    model.agent("CHECK-THIS", {{Say{"Status: done"}}});
    model.judge({ScriptedModel::met()});
    ScriptedModel other{"gpt-e2e"};
    other.also_lists("claude-sonnet-e2e");
    const auto at_home = FakeProvider::start(other.responder());
    const auto at_work = FakeProvider::start(model.responder());
    REQUIRE(at_home.has_value());
    REQUIRE(at_work.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    std::filesystem::create_directories(repo->root() / ".claude" / "agents");
    std::ofstream(repo->root() / ".claude" / "agents" / "checker.md")
        << "---\nname: checker\ndescription: checks\nmodel: sonnet\n---\nYou check.\n";
    LolWorld world{(*at_home)->base_url()};
    world.set("ANTHROPIC_API_KEY=");
    world.set("ANTHROPIC_BASE_URL=");
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[home.router]\nurl = \"{}\"\nkey = \"KEY-HOME-0123456789\"\n"
                       "[work.router]\nurl = \"{}\"\nkey = \"KEY-WORK-0123456789\"\n",
                       (*at_home)->base_url(),
                       (*at_work)->base_url());
    REQUIRE(world.run(repo->root(), {"use", "work"}).has_value());
    const auto ran = world.run(repo->root(), {"-m", "gpt e2e", "-p", "MAIN-GOAL check it"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << model.misses_text() << other.misses_text());
    CHECK(ran->exit.code == 0);
    CHECK_FALSE(asked(**at_work, "MAIN-GOAL").empty());
    CHECK_FALSE(asked(**at_work, "CHECK-THIS").empty());
    CHECK(asked(**at_home, "").empty());
    CHECK(ran->err.contains("is only in another profile, home.router/claude-sonnet-e2e"));
}

TEST_CASE("e2e: a router named in the words that cannot be used says why", "[e2e]") {
    ScriptedModel model{"claude-e2e"};
    model.main({{Call{"s0", "set_models", R"({"role":"worker","model":"gpt from work"})"}},
                {Say{report("told")}}});
    model.judge({ScriptedModel::met()});
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*provider)->base_url()};
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << "[work.router]\nurl = \"http://127.0.0.1:9\"\nkey = \"$NOT_SET_HERE\"\n";
    const auto ran = world.run(repo->root(), {"-p", "MAIN-GOAL workers gpt from work"});
    REQUIRE(ran.has_value());
    INFO(show(*ran) << model.misses_text());
    const auto told = asked(**provider, "no list from work.router: key $NOT_SET_HERE is not set");
    REQUIRE_FALSE(told.empty());
    CHECK(told.front().contains("lol connect http://127.0.0.1:9 work"));
}

TEST_CASE("e2e: a default model whose provider this terminal lacks says so", "[e2e]") {
    // Failure first: `no model matches "gone.router/glm-9"`, with nobody having typed that.
    ScriptedModel model{"claude-e2e"};
    const auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    const TempDir cwd{"default"};
    const LolWorld world{(*provider)->base_url()};
    std::filesystem::create_directories(world.home() / ".lol");
    {
        auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        REQUIRE(lol::store::kv::set(*db, "default_model", "gone.router/glm-9").has_value());
    }
    const auto ran = world.run(cwd.path(), {"-p", "hello"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 2);
    CHECK(ran->err == "lol: your default model is gone.router/glm-9, and gone.router is not set up "
                      "in this terminal\nfix: lol use env (or set its key again)\n");
    const auto used = world.run(cwd.path(), {"use", "env"}); // what it says works
    REQUIRE(used.has_value());
    CHECK(used->exit.code == 0);
}

TEST_CASE("e2e: /effort offers the levels the model has, and sends the one that was picked",
          "[e2e]") {
    ScriptedModel model{"claude-e2e"};
    model.main({{Say{"FIRST-ANSWER"}}, {Say{"SECOND-ANSWER"}}});
    Repl repl{
        listing(R"({"data":[{"type":"model","id":"claude-e2e","max_input_tokens":1000000,)"
                R"("max_tokens":32000,"capabilities":{"thinking":{"supported":true,"types":)"
                R"({"adaptive":{"supported":true}}},"effort":{"supported":true,)"
                R"("low":{"supported":true},"medium":{"supported":true},"high":{"supported":true},)"
                R"("xhigh":{"supported":true},"max":{"supported":true}}}}],"has_more":false})",
                model.responder())};
    repl.start();
    repl.type("/effort");
    REQUIRE(repl.shows("auto    off    low    medium    high    xhigh    max"));
    repl.press("\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C\r"); // five to the right of auto
    REQUIRE(repl.shows("thinking: xhigh until you leave lol"));
    repl.type("hello");
    REQUIRE(repl.shows("FIRST-ANSWER"));
    CHECK(repl.sends(R"("effort":"xhigh")"));
    repl.mark();
    repl.type("/effort most");
    CHECK(repl.shows("it takes auto, off, low, medium, high, xhigh, max"));
    repl.type("/effort auto");
    CHECK(repl.shows("thinking: auto ("));
    CHECK(repl.quit());
}

TEST_CASE("e2e: /effort says when the model gets less than was asked for", "[e2e]") {
    ScriptedModel model{"claude-e2e"};
    model.main({{Say{"FIRST-ANSWER"}}});
    Repl repl{listing(R"({"data":[{"id":"claude-e2e","owned_by":"zai","context_length":200000,)"
                      R"("reasoning":{"supported":true,"effort":["low","high"]}}]})",
                      model.responder())};
    repl.start();
    repl.type("/effort max");
    CHECK(repl.shows("claude-e2e is not known to take that: it gets high"));
    repl.mark();
    repl.type("/effort");
    CHECK(repl.shows("auto    off    low    high"));
    repl.esc();
    CHECK(repl.quit());
}
