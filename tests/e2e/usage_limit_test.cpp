// A usage limit names its reset, and the user may lift it before that: they top up, or move to a
// larger plan. lol by itself asks nobody until the reset; a line they type is asked for real.
#include "support/repl.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <string>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

std::string model_of(const std::string& body) {
    return std::string{boost::json::parse(body).at("model").as_string()};
}

// The provider's limit: every model call is refused until so many hours from now. 0: lifted.
struct Limit {
    std::atomic<int> hours{1};
    std::string of{}; // of this model alone

    [[nodiscard]] Responder before(Responder model) {
        return [this, model = std::move(model)](const HttpRequest& q) {
            const int left = hours;
            if (q.method != "POST" || left == 0 || (!of.empty() && model_of(q.body) != of)) {
                return model(q);
            }
            const auto reset = std::chrono::floor<std::chrono::seconds>(
                std::chrono::system_clock::now() + std::chrono::hours{left});
            return HttpResponse{
                .status = 429,
                .content_type = "application/json",
                .body = std::format(R"({{"type":"error","error":{{"type":"rate_limit_error",)"
                                    R"("message":"limit reached, resets at {:%FT%TZ}"}}}})",
                                    reset),
                .event_gap = {}};
        };
    }
};

} // namespace

TEST_CASE("e2e: after a usage limit the line that says it is lifted reaches the provider",
          "[e2e]") {
    // They topped up two seconds after the refusal. lol said "out of fuel until 16:40" to every
    // line from then on and sent nothing; a second lol beside it worked at once.
    ScriptedModel model{kModel};
    model.main({{Say{"WENT-ON"}}, {Say{"HEARD"}}}); // the second to a line typed meanwhile
    Limit limit;
    Repl repl{limit.before(model.responder())};
    repl.start({"-m", kModel});
    repl.type("THE-ASK");
    REQUIRE(repl.shows(" is out of fuel until "));
    const auto refused = repl.asked_with("THE-ASK");
    limit.hours = 0;

    SECTION("after an Esc") {
        repl.esc();
        REQUIRE(repl.shows("stopped"));
        repl.type("I topped up, go on");
    }
    SECTION("while the run still waits") {
        repl.type("I topped up, go on");
    }
    INFO(repl.since());
    CHECK(repl.shows("WENT-ON", 30s));
    CHECK(repl.asked_with("THE-ASK") > refused);
    CHECK(repl.done());
    CHECK(repl.quit());
}

TEST_CASE("e2e: a model that is picked is asked for real before any line is typed", "[e2e]") {
    // An agent found it out of fuel for three hours. They topped up and picked it; what wakes main
    // then is the end of a command, and no line of theirs.
    constexpr const char* kSpent = "claude-e2e-2";
    ScriptedModel model{kModel};
    model.also_lists(kSpent);
    const Gate gate{"", "command"};
    auto in_background = gate.bash();
    in_background.insert(in_background.size() - 1, R"(,"background":true)");
    model.main(
        {{Call{"t0", "bash", in_background},
          Call{"t1",
               "task",
               std::format(R"({{"prompt":"THE-ERRAND","why":"test","model":"{}"}})", kSpent)}},
         {Say{"IT-IS-OUT"}},
         {Say{"HEARD-THE-COMMAND"}}});
    model.agent("THE-ERRAND", {{Say{"ERRAND-DONE"}}}); // the next of its models does it
    Limit limit{.hours = 3, .of = kSpent};
    Repl repl{limit.before(model.responder())};
    const Gate here{repl.root(), "command"};
    repl.start({"-m", kModel});
    repl.type("THE-ASK");
    REQUIRE(repl.shows("IT-IS-OUT"));
    REQUIRE(repl.done());
    const auto asked = [&] { return std::ranges::count(repl.asked(), limit.of, model_of); };
    REQUIRE(asked() == 1);
    limit.hours = 0;
    repl.mark();
    repl.type(std::format("/model {}", kSpent));
    REQUIRE(repl.shows("saved as the default"));
    here.open();
    CHECK(repl.shows("HEARD-THE-COMMAND", 30s));
    INFO(repl.since());
    CHECK_FALSE(repl.since().contains("out of fuel"));
    CHECK(asked() == 2);
    CHECK(repl.quit());
}

TEST_CASE("e2e: a limit that still holds is asked once for each line, and its new time told",
          "[e2e]") {
    ScriptedModel model{kModel};
    Limit limit;
    Repl repl{limit.before(model.responder())};
    repl.start({"-m", kModel});
    repl.type("THE-ASK");
    REQUIRE(repl.shows(" is out of fuel until "));
    const auto refused = repl.asked_with("THE-ASK");
    repl.mark();
    limit.hours = 3;
    repl.type("is it back?");
    REQUIRE(repl.reads_until(60s, [&repl] { // a second later it is one minute less
        return repl.since().contains("(3h00m)") || repl.since().contains("(2h59m)");
    }));
    CHECK(repl.stays_quiet(repl.asked().size()));
    CHECK(repl.asked_with("THE-ASK") == refused + 1);
    repl.mark();
    repl.type("and now?"); // the same answer is an answer
    REQUIRE(repl.shows(" is out of fuel until "));
    CHECK(repl.asked_with("THE-ASK") == refused + 2);
    CHECK(repl.quit());
}
