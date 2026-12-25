// `/model` over two routers: whose accounts there are, and how they stand.
#include "support/fake_provider.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

HttpResponse json_reply(std::string body) {
    return {.status = 200,
            .content_type = "application/json",
            .body = std::move(body),
            .event_gap = {}};
}

// multi-ai-router with one model of `source`, whose accounts stand as `counts` says.
Responder router(std::string model, std::string source, std::string counts, Responder answer) {
    return [=, answer = std::move(answer)](const HttpRequest& r) {
        const std::string_view target = r.target;
        if (target.ends_with("/models")) {
            return json_reply(
                std::format(R"({{"object":"list","data":[{{"id":"{}","owned_by":"{}",)"
                            R"("billing_class":"subscription","context_length":200000}}]}})",
                            model,
                            source));
        }
        if (target.ends_with("/providers")) {
            // Longer than the screen takes to be drawn, less than it waits for.
            std::this_thread::sleep_for(400ms);
            return json_reply(
                std::format(R"({{"object":"list","data":[{{"id":"{}",{},"cooling":[],)"
                            R"("billing":{{"subscription":1}}}}]}})",
                            source,
                            counts));
        }
        return answer(r);
    };
}

} // namespace

TEST_CASE("e2e: the first /model says how every profile's accounts stand, the one in use first",
          "[e2e]") {
    const ScriptedModel model{"claude-e2e-1"};
    auto work =
        FakeProvider::start(router("claude-e2e-1",
                                   "anthropic-oauth",
                                   R"("accounts":4,"available":3,"active":3,"needs_reauth":1)",
                                   model.responder()));
    auto home = FakeProvider::start(router("gpt-e2e-1",
                                           "openai-oauth",
                                           R"("accounts":2,"available":2,"active":2)",
                                           model.responder()));
    REQUIRE(work.has_value());
    REQUIRE(home.has_value());
    Repl repl{model};
    auto& world = repl.world();
    world.set("ANTHROPIC_API_KEY="); // no provider but the two of the config
    world.set("ANTHROPIC_BASE_URL=");
    // The profile in use is the second one.
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[home.router]\nurl = \"{}\"\nkey = \"KEY-HOME-0123456789\"\n"
                       "[work.router]\nurl = \"{}\"\nkey = \"KEY-WORK-0123456789\"\n",
                       (*home)->base_url(),
                       (*work)->base_url());
    repl.start({"-m", "work.router/claude-e2e-1"});
    CHECK((*home)->requests().empty()); // so nobody knows yet how its accounts stand
    repl.mark();
    repl.type("/model");
    REQUIRE(repl.shows("Enter: its models"));
    const auto screen = repl.since();
    INFO(screen);
    const auto in_use = screen.find("Claude    work   3 of 4 ready · 1 needs login");
    const auto other = screen.find("ChatGPT   home   2 of 2 ready");
    CHECK(in_use != std::string::npos);
    CHECK(other != std::string::npos);
    CHECK(in_use < other);
    CHECK(screen.find("subscriptions") < in_use);
    repl.esc();
    CHECK(repl.shows("model: work.router/claude-e2e-1 (unchanged)"));
    REQUIRE(repl.quit());
}
