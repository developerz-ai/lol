// A router with several accounts behind it, as the user sees it: what is left of the pool in
// /usage, and a run that ends with the router's own words when only a person can go on.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <string_view>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

HttpResponse json_reply(int status, std::string body) {
    return {.status = status,
            .content_type = "application/json",
            .body = std::move(body),
            .event_gap = {}};
}

// multi-ai-router 2.97 around a scripted model. How its accounts stand takes it `slow` to say.
Responder router(Responder answer, bool logged_out = false, std::chrono::milliseconds slow = 0ms) {
    return [answer = std::move(answer), logged_out, slow](const HttpRequest& r) {
        const std::string_view target = r.target;
        if (target.ends_with("/models")) {
            return json_reply(200,
                              R"({"object":"list","data":[{"id":"claude-e2e-1","owned_by":)"
                              R"("anthropic-oauth","billing_class":"subscription",)"
                              R"("context_length":200000,"max_completion_tokens":32000}]})");
        }
        if (target.ends_with("/providers")) {
            auto reply =
                json_reply(200,
                           "{\n\n" // the pause is at the blank line
                           R"("object":"list","data":[{"id":"anthropic-oauth","accounts":4,)"
                           R"("available":3,"needs_reauth":1,"cooling":[]},{"id":"openai-oauth",)"
                           R"("accounts":1,"available":1,"needs_reauth":0,"cooling":[]}]})");
            reply.event_gap = slow;
            return reply;
        }
        if (r.method == "POST" && logged_out) {
            return json_reply(
                503,
                R"({"type":"error","error":{"type":"no_healthy_account","code":)"
                R"("no_healthy_account","message":"no healthy account: claude-max-2 lost its login; )"
                R"(an admin must reconnect it at https://router.example.com/accounts","router":)"
                R"({"wall":"human","scope":"pool","retryable":false,"retry_after_s":null}}})");
        }
        return answer(r);
    };
}

ScriptedModel one_turn() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Say{"hello\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                     "nothing.\nNext: nothing."}}});
    model.judge({ScriptedModel::met()});
    return model;
}

// lol gives the router a moment to answer, and a busy machine takes longer: the user asks again.
bool usage_says(Repl& repl, std::string_view text) {
    for (int i = 0; i < 20; ++i) {
        repl.mark();
        repl.type("/usage");
        if (repl.shows(text, 3s)) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("e2e: /usage says how the accounts behind a router stand", "[e2e]") {
    const auto model = one_turn();
    Repl repl{router(model.responder())};
    repl.start();
    repl.type("say hello");
    REQUIRE(repl.done());
    CHECK(usage_says(repl, "account  env.anthropic · pool 4/5 ready, 1 needs login"));
    REQUIRE(repl.quit());
}

TEST_CASE("e2e: /usage says so when a slow router has not told how its accounts stand", "[e2e]") {
    // Failure first: it left the line out, as for a provider without accounts.
    const auto model = one_turn();
    Repl repl{router(model.responder(), /*logged_out=*/false, /*slow=*/10min)};
    repl.start();
    repl.type("say hello");
    REQUIRE(repl.done());
    CHECK(usage_says(repl, "account  env.anthropic · not known yet"));
    REQUIRE(repl.quit()); // and does not wait for it either
}

TEST_CASE("e2e: accounts that need a login end the run with the router's words", "[e2e]") {
    const auto model = one_turn();
    auto provider = FakeProvider::start(router(model.responder(), true));
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    const auto ran = world.run(repo->root(), {"-p", "say hello"});
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 2);
    CHECK(ran->err.contains("503 — no healthy account: claude-max-2 lost its login"));
    CHECK(ran->err.contains("https://router.example.com/accounts"));
}
