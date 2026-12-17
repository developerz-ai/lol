#include "lol/agent/ask.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace lol;
using namespace lol::agent;

namespace {

class FakeAsker final : public Asker {
public:
    boost::asio::awaitable<std::vector<Decision>> ask(std::vector<Question> questions) override {
        ++asked;
        std::vector<Decision> out;
        for (auto& q : questions) {
            out.push_back({.question = q.text, .answer = q.options.back(), .by_user = true});
        }
        co_return out;
    }

    void decided(const std::vector<Decision>& decisions) override { last = decisions; }

    int asked = 0;
    std::vector<Decision> last;
};

constexpr std::string_view kOne = R"({"questions":[{"q":"Color?","options":["blue","red"]}]})";

CallOutcome call(Asking& asking, std::string_view args) {
    provider::ToolCall c;
    c.id = "c1";
    c.name = "ask";
    c.args = boost::json::parse(args).as_object();
    boost::asio::io_context io;
    const auto tool = asking.tool();
    auto done = boost::asio::co_spawn(io, tool.run(c, CallContext{}), boost::asio::use_future);
    io.run();
    return done.get();
}

std::string same(std::string_view text) {
    return std::string{text};
}

bool not_yet() {
    return false;
}

} // namespace

TEST_CASE("ask: what is no question is refused and leaves the one chance", "[agent]") {
    FakeAsker asker;
    Asking asking{asker, true, {}, not_yet, same};
    for (const std::string_view bad :
         {R"({})",
          R"({"questions":[]})",
          R"({"questions":[{"q":"a","options":["x"]}]})",
          R"({"questions":[{"q":" ","options":["x","y"]}]})",
          R"({"questions":[{"q":"a","options":["x","x"]}]})",
          R"({"questions":[{"q":"a","options":["1","2","3","4","5"]}]})",
          R"({"questions":[1]})",
          R"({"questions":[{"q":"a","options":["x","y"]},
                                          {"q":"b","options":["x","y"]},{"q":"c","options":["x","y"]},
                                          {"q":"d","options":["x","y"]},{"q":"e","options":["x","y"]}]})"}) {
        INFO(bad);
        const auto out = call(asking, bad);
        CHECK(out.result.is_error);
        CHECK(out.malformed);
    }
    CHECK(asker.asked == 0);
    CHECK_FALSE(call(asking, kOne).result.is_error);
}

TEST_CASE("ask: once, and not after a change", "[agent]") {
    FakeAsker asker;
    Asking asking{asker, true, {}, not_yet, same};
    const auto first = call(asking, kOne);
    CHECK(first.result.content.starts_with("1. Color?: red (chosen by the user)"));
    CHECK(asking.decisions().size() == 1);
    const auto second = call(asking, kOne);
    CHECK(second.result.is_error);
    CHECK_FALSE(second.malformed);
    CHECK(second.result.content.contains("a run asks once"));
    CHECK(second.result.content.contains("1. Color?: red (chosen by the user)"));

    Asking late{asker, true, {}, [] { return true; }, same};
    CHECK(call(late, kOne).result.content.contains("the work has begun"));
    CHECK(asker.asked == 1);
    CHECK(late.decisions().empty());
}

TEST_CASE("ask: a run nobody just started takes the first options, or the earlier answers",
          "[agent]") {
    FakeAsker asker;
    Asking wake{asker, false, {}, not_yet, same};
    CHECK(call(wake, kOne).result.content.starts_with("1. Color?: blue (default, no answer)"));
    CHECK(asker.last == wake.decisions());
    const std::vector<Decision> earlier{{.question = "Size?", .answer = "big", .by_user = true}};
    Asking resumed{asker, false, earlier, not_yet, same};
    const auto again = call(resumed, kOne); // another question: no answer from the earlier one
    CHECK(again.result.is_error);
    CHECK(again.result.content.contains("a run asks once"));
    CHECK(again.result.content.contains("1. Size?: big (chosen by the user)"));
    CHECK(resumed.decisions() == earlier);
    CHECK(asker.asked == 0);
}

TEST_CASE("ask: an answer is scrubbed before anyone gets it", "[agent]") {
    FakeAsker asker;
    Asking asking{asker, true, {}, not_yet, [](std::string_view) { return std::string{"CLEAN"}; }};
    CHECK_FALSE(call(asking, kOne).result.content.contains("red"));
    CHECK(asker.last.at(0).answer == "CLEAN");
    CHECK(asking.decisions().at(0).answer == "CLEAN");
}
