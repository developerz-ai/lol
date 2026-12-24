// `/model` on a terminal: the picker, a typed name, and the choice as the default of later runs.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <string>
#include <string_view>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

Say report(std::string_view first) {
    return Say{std::string{first} + "\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                                    "nothing.\nNext: nothing."};
}

ScriptedModel two_models() {
    ScriptedModel model{"claude-e2e-one"};
    model.also_lists("claude-e2e-two");
    model.main({{report("first answer")}, {report("second answer")}});
    model.judge({ScriptedModel::met()});
    return model;
}

// Every model request from `from` on whose body holds `needle` (and not `except`) ran on `model`,
// and there is one.
bool ran_on(const FakeProvider& provider,
            std::size_t from,
            std::string_view needle,
            std::string_view model,
            std::string_view except = {}) {
    const auto requests = provider.requests();
    const auto field = "\"model\":\"" + std::string{model} + "\"";
    bool seen = false;
    for (std::size_t i = from; i < requests.size(); ++i) {
        const auto& r = requests[i];
        if (r.method != "POST" || !r.body.contains(needle) ||
            (!except.empty() && r.body.contains(except))) {
            continue;
        }
        if (!r.body.contains(field)) {
            return false;
        }
        seen = true;
    }
    return seen;
}

std::size_t count(std::string_view text, std::string_view needle) {
    std::size_t n = 0;
    for (auto at = text.find(needle); at != std::string_view::npos;
         at = text.find(needle, at + needle.size())) {
        ++n;
    }
    return n;
}

// The run is over: until then lol refuses /model.
bool idle(Child& lol) {
    return lol.wait_for_output("\x1b]2;✓ lol", 30s);
}

// Types `line` until `effect` has shown up `times` times: what was typed before the editor took the
// terminal back can be lost, and just needs the line again.
bool enter(Child& lol, std::string_view line, std::string_view effect, std::size_t times = 1) {
    for (int i = 0; i < 6; ++i) {
        if (!lol.write(std::string{line} + "\r")) {
            return false;
        }
        if (lol.wait_for_output(effect, 10s, times)) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("e2e: /model opens the picker, switches the session and becomes the default", "[e2e]") {
    const auto model = two_models();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2)); // the editor's own prompt: it owns the tty now
    REQUIRE(lol->write("/goal BEFORE-SWITCH say hello\r"));
    const bool first = lol->wait_for_output("judge: met", 30s);
    INFO(lol->out());
    REQUIRE(first);
    // Nothing saved yet: the first model listed.
    CHECK(ran_on(**provider, 0, "BEFORE-SWITCH", "claude-e2e-one"));

    REQUIRE(idle(*lol));
    // Esc keeps the model.
    const bool listed = enter(*lol, "/model", "claude-e2e-two");
    INFO(lol->out());
    REQUIRE(listed);
    REQUIRE(lol->write("\x1b"));
    REQUIRE(lol->wait_for_output("claude-e2e-one (unchanged)", 10s));

    REQUIRE(enter(*lol, "/model", "claude-e2e-two", count(lol->out(), "claude-e2e-two") + 1));
    REQUIRE(lol->write("two\r")); // filter, Enter
    const bool switched = lol->wait_for_output("claude-e2e-two · saved as the default", 30s);
    INFO(lol->out());
    REQUIRE(switched);
    // Who runs what from now on, said with the pick.
    CHECK(lol->wait_for_output("staff: every role on claude-e2e-two", 10s));

    const auto before = (*provider)->requests().size();
    const bool second = enter(*lol, "/goal AFTER-SWITCH go on", "second answer");
    INFO(lol->out());
    REQUIRE(second);
    REQUIRE(lol->wait_for_output("judge: met", 30s, 2));
    CHECK(ran_on(**provider, before, "AFTER-SWITCH", "claude-e2e-two")); // the judge included
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);

    const auto from = (*provider)->requests().size();
    const auto later = world.run(repo->root(), {"-p", "LATER-RUN say hello"});
    REQUIRE(later.has_value());
    INFO(show(*later));
    CHECK(later->exit.code == 0);
    CHECK(ran_on(**provider, from, "LATER-RUN", "claude-e2e-two"));
}

TEST_CASE("e2e: /model <name> takes a fuzzy or exact ref and refuses an unknown one", "[e2e]") {
    const auto model = two_models();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2));
    const bool refused = enter(*lol, "/model no-such-model", "/model: ");
    INFO(lol->out());
    REQUIRE(refused);
    CHECK_FALSE(lol->out().contains("saved as the default"));

    REQUIRE(enter(*lol, "/model e2e two", "e2e two → env.anthropic/claude-e2e-two · saved"));
    CHECK(lol->wait_for_output("staff: every role on claude-e2e-two", 10s));
    REQUIRE(enter(*lol,
                  "/model env.anthropic/claude-e2e-one",
                  "model: env.anthropic/claude-e2e-one · saved"));
    const bool answered = enter(*lol, "ON-ONE say hello", "first answer");
    INFO(lol->out());
    REQUIRE(answered);
    CHECK(ran_on(**provider, 0, "ON-ONE", "claude-e2e-one"));
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);
}

TEST_CASE("e2e: set_models for the main agent says it waits, then the next message runs on it",
          "[e2e]") {
    ScriptedModel model{"claude-e2e-one"};
    model.also_lists("claude-e2e-two");
    model.main({
        {Call{"t0", "set_models", R"({"role":"main","model":"e2e two"})"}},
        {report("first answer")},
        {report("second answer")},
    });
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};

    auto lol = world.start(repo->root(), {}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2));
    const bool first = enter(*lol, "/goal ORCHESTRATE with claude-e2e-two", "judge: met");
    INFO(lol->out());
    REQUIRE(first);
    CHECK(ran_on(**provider, 0, "ORCHESTRATE", "claude-e2e-one"));
    const auto sent = sent_tool_result((*provider)->requests(), "t0");
    REQUIRE(sent.has_value());
    const auto answer = sent.value_or(SentToolResult{.request = 0, .is_error = true, .text = {}});
    CHECK_FALSE(answer.is_error);
    CHECK(answer.text.contains("the main agent stays on env.anthropic/claude-e2e-one"));
    CHECK(answer.text.contains("the change applies from their next message"));
    REQUIRE(idle(*lol));

    const auto before = (*provider)->requests().size();
    const bool second = enter(*lol, "/goal NEXT-MESSAGE go on", "second answer");
    INFO(lol->out());
    REQUIRE(second);
    REQUIRE(lol->wait_for_output("judge: met", 30s, 2));
    // Only main was moved: the judge, whose prompt quotes the message too, stays where it was.
    constexpr std::string_view kJudge = "You are the judge of an autonomous engineering run";
    CHECK(ran_on(**provider, before, "NEXT-MESSAGE", "claude-e2e-two", kJudge));
    CHECK(ran_on(**provider, before, kJudge, "claude-e2e-one"));
    const auto exit = quit(*lol);
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);

    // Session scope: a later lol starts on its own default again.
    const auto from = (*provider)->requests().size();
    const auto later = world.run(repo->root(), {"-p", "LATER-RUN say hello"});
    REQUIRE(later.has_value());
    CHECK(ran_on(**provider, from, "LATER-RUN", "claude-e2e-one"));
}

TEST_CASE("e2e: a provider that does not list its models gives no default to a typo", "[e2e]") {
    const auto model = two_models();
    auto provider = FakeProvider::start([answer = model.responder()](const HttpRequest& r) {
        if (r.target.contains("/models")) {
            return HttpResponse{
                .status = 500, .content_type = "application/json", .body = "{}", .event_gap = {}};
        }
        return answer(r);
    });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    auto lol = world.start(repo->root(), {"-m", "env.anthropic/claude-e2e-one"}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2));
    const bool refused = enter(*lol, "/model env.anthropic/claude-e2e-tow", "cannot check");
    INFO(lol->out());
    CHECK(refused);
    CHECK_FALSE(lol->out().contains("saved as the default"));
    REQUIRE(quit(*lol).has_value());
}

TEST_CASE("e2e: -m <name> finds a model that shipped after the lists were cached", "[e2e]") {
    const auto model = two_models();
    auto shipped = std::make_shared<std::atomic<bool>>(false);
    auto lists = std::make_shared<std::atomic<int>>(0);
    auto provider =
        FakeProvider::start([answer = model.responder(), shipped, lists](const HttpRequest& r) {
            if (r.target.contains("/models") && ++*lists > 0 && !*shipped) {
                return HttpResponse{
                    .status = 200,
                    .content_type = "application/json",
                    .body = R"({"data":[{"type":"model","id":"claude-e2e-one"}],"has_more":false})",
                    .event_gap = {}};
            }
            return answer(r);
        });
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto before = world.run(repo->root(), {"models"});
    REQUIRE(before.has_value());
    REQUIRE(before->out.contains("claude-e2e-one"));
    REQUIRE_FALSE(before->out.contains("claude-e2e-two")); // cached

    *shipped = true;
    const auto result = world.run(repo->root(), {"-m", "e2e two", "-p", "NEW-MODEL go"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    CHECK(ran_on(**provider, 0, "NEW-MODEL", "claude-e2e-two"));

    const int asked = *lists;
    const auto typo = world.run(repo->root(), {"-m", "no-such-model", "-p", "go"});
    REQUIRE(typo.has_value());
    CHECK(typo->exit.code == 2);
    CHECK(*lists == asked + 1); // one more look, not a loop
}

TEST_CASE("e2e: -m <name> finds a newly shipped model while another provider is down", "[e2e]") {
    const auto model = two_models();
    auto later = std::make_shared<std::atomic<bool>>(false);
    auto shipping = FakeProvider::start([answer = model.responder(), later](const HttpRequest& r) {
        if (r.target.contains("/models") && !*later) {
            return HttpResponse{
                .status = 200,
                .content_type = "application/json",
                .body = R"({"data":[{"type":"model","id":"claude-e2e-one"}],"has_more":false})",
                .event_gap = {}};
        }
        return answer(r);
    });
    auto failing = FakeProvider::start([later](const HttpRequest&) {
        return HttpResponse{.status = *later ? 500 : 200,
                            .content_type = "application/json",
                            .body = R"({"data":[{"id":"gpt-e2e"}]})",
                            .event_gap = {}};
    });
    REQUIRE(shipping.has_value());
    REQUIRE(failing.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    LolWorld world{(*shipping)->base_url()};
    world.set("OPENAI_API_KEY=e2e-not-a-real-key");
    world.set("OPENAI_BASE_URL=" + (*failing)->base_url());
    const auto before = world.run(repo->root(), {"models"});
    REQUIRE(before.has_value());
    INFO(show(*before));
    REQUIRE(before->out.contains("claude-e2e-one"));
    REQUIRE(before->out.contains("gpt-e2e")); // both lists are cached now

    *later = true;
    const auto result = world.run(repo->root(), {"-m", "e2e two", "-p", "NEW-MODEL go"});
    REQUIRE(result.has_value());
    INFO(show(*result));
    CHECK(result->exit.code == 0);
    CHECK(ran_on(**shipping, 0, "NEW-MODEL", "claude-e2e-two"));
}

TEST_CASE("e2e: a resumed session goes on with its own model", "[e2e]") {
    const auto model = two_models();
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto first =
        world.run(repo->root(), {"-m", "env.anthropic/claude-e2e-two", "-p", "FIRST go"});
    REQUIRE(first.has_value());
    REQUIRE(first->exit.code == 0);
    const auto from = (*provider)->requests().size();
    const auto resumed = world.run(repo->root(), {"-c", "-p", "RESUMED go"});
    REQUIRE(resumed.has_value());
    INFO(show(*resumed));
    CHECK(ran_on(**provider, from, "RESUMED", "claude-e2e-two")); // the default is one
}
