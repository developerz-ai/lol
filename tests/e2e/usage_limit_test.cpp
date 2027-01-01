// A usage limit names its reset, and the user may lift it before that: they top up, or move to a
// larger plan. lol by itself asks nobody until the reset; a line they type is asked for real.
#include "support/repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <format>
#include <string>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr const char* kModel = "claude-e2e-1";

// The provider's limit: every model call is refused until so many hours from now. 0: lifted.
struct Limit {
    std::atomic<int> hours{1};

    [[nodiscard]] Responder before(Responder model) {
        return [this, model = std::move(model)](const HttpRequest& q) {
            const int left = hours;
            if (q.method != "POST" || left == 0) {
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
    SECTION("after the same model was picked again") {
        repl.esc();
        REQUIRE(repl.shows("stopped"));
        repl.type(std::format("/model {}", kModel));
        REQUIRE(repl.shows("saved as the default"));
        repl.type("go on");
    }
    INFO(repl.since());
    CHECK(repl.shows("WENT-ON", 30s));
    CHECK(repl.asked_with("THE-ASK") > refused);
    CHECK(repl.done());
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
    REQUIRE(repl.shows("(3h00m)"));
    CHECK(repl.stays_quiet(repl.asked().size()));
    CHECK(repl.asked_with("THE-ASK") == refused + 1);
    repl.mark();
    repl.type("and now?"); // the same answer is an answer
    REQUIRE(repl.shows(" is out of fuel until "));
    CHECK(repl.asked_with("THE-ASK") == refused + 2);
    CHECK(repl.quit());
}
