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
    boost::asio::awaitable<std::vector<Decision>> ask(std::vector<Question> questions,
                                                      bool waits) override {
        ++asked;
        waited = waits;
        std::vector<Decision> out;
        for (auto& q : questions) {
            out.push_back({.question = q.text, .answer = q.options.back(), .by_user = true});
        }
        co_return out;
    }

    void decided(const std::vector<Decision>& decisions) override { last = decisions; }

    int asked = 0;
    bool waited = false;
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

TEST_CASE("ask: what is no question is refused and asks nobody", "[agent]") {
    FakeAsker asker;
    Asking asking{&asker, AskMode::screen, {}, not_yet, same};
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
        CHECK_FALSE(out.ends_run);
    }
    CHECK(asker.asked == 0);
    CHECK_FALSE(call(asking, kOne).result.is_error);
}

TEST_CASE("ask: round after round in the start phase, refused once the work has begun", "[agent]") {
    FakeAsker asker;
    bool begun = false;
    Asking asking{&asker, AskMode::screen, {}, [&begun] { return begun; }, same};
    for (int round = 1; round <= 3; ++round) {
        const auto out = call(asking, kOne);
        INFO(round);
        CHECK_FALSE(out.result.is_error);
        CHECK_FALSE(out.ends_run);
        CHECK(out.result.content.starts_with("1. Color?: red (chosen by the user)"));
    }
    CHECK(asker.asked == 3);
    CHECK_FALSE(asker.waited);
    CHECK(asking.decisions().size() == 3); // each round adds to the run's picks
    CHECK(asker.last.size() == 1);         // the screen is told of the new ones only

    begun = true;
    const auto late = call(asking, kOne);
    CHECK(late.result.is_error);
    CHECK_FALSE(late.malformed);
    CHECK_FALSE(late.ends_run);
    CHECK(late.result.content.starts_with("not asked: the work has begun"));
    CHECK(late.result.content.contains("say why in the report"));
    CHECK(late.result.content.contains("Already decided:\n1. Color?: red (chosen by the user)"));
    CHECK(asker.asked == 3);
    CHECK(asking.pending().empty());
}

TEST_CASE("ask: in a plain line it is open at any time", "[agent]") {
    FakeAsker asker;
    Asking asking{&asker, AskMode::any_time, {}, [] { return true; }, same};
    const auto out = call(asking, kOne);
    CHECK_FALSE(out.result.is_error);
    CHECK_FALSE(out.ends_run);
    CHECK(out.result.content == "1. Color?: red (chosen by the user)\n"); // and no word of a cutoff
    CHECK(asker.asked == 1);
    CHECK(asker.waited);
}

TEST_CASE("ask: with nobody at the keyboard the questions end the run, begun or not", "[agent]") {
    for (const bool begun : {false, true}) {
        INFO(begun);
        FakeAsker asker;
        Asking asking{&asker, AskMode::stop, {}, [begun] { return begun; }, same};
        const auto out =
            call(asking,
                 R"({"questions":[{"q":"Host?","options":["pages","netlify"],"why":"deploy"}]})");
        CHECK_FALSE(out.result.is_error);
        CHECK(out.ends_run);
        CHECK(out.result.content.contains("the run stops after this step"));
        CHECK(asker.asked == 0); // never blocks, never takes the first options
        CHECK(asking.decisions().empty());
        REQUIRE(asking.pending().size() == 1);
        CHECK(asking.pending()[0] ==
              Question{.text = "Host?", .options = {"pages", "netlify"}, .why = "deploy"});
    }
    Asking nobody{nullptr, AskMode::screen, {}, not_yet, same}; // no screen to ask on: the same
    CHECK(call(nobody, kOne).ends_run);
}

TEST_CASE("ask: its description says when it is open: a message, a run, nobody there", "[agent]") {
    FakeAsker asker;
    Asking asking{&asker, AskMode::screen, {}, not_yet, same};
    const auto text = asking.tool().def.description;
    // What only the user can settle is a run's limit: a message is from someone who is there, and
    // asks when the answer would change the work (prompts/system.md).
    const auto message =
        text.find("In a message: at any time, when the answer would change the work");
    const auto run = text.find("In a run: only before your first change");
    const auto never = text.find("never scope, design or approval");
    REQUIRE(message != std::string::npos);
    REQUIRE(run != std::string::npos);
    CHECK(message < run);
    CHECK(run < never);
    CHECK(text.find("60 s") > run); // no message is taken for granted
    CHECK(text.contains("With nobody there (-p)"));
}

TEST_CASE("ask: earlier picks stay with a run that goes on", "[agent]") {
    FakeAsker asker;
    const std::vector<Decision> earlier{{.question = "Size?", .answer = "big", .by_user = true}};
    Asking resumed{&asker, AskMode::screen, earlier, [] { return true; }, same};
    CHECK(resumed.decisions() == earlier);
    CHECK(call(resumed, kOne).result.content.contains("1. Size?: big (chosen by the user)"));
}

TEST_CASE("ask: the user's own answers count as their words, a default does not", "[agent]") {
    FakeAsker asker;
    std::vector<std::string> heard;
    const std::vector<Decision> earlier{
        {.question = "Workers?", .answer = "glm 5.1", .by_user = true},
        {.question = "Judge?", .answer = "gpt 6", .by_user = false}};
    Asking asking{&asker, AskMode::screen, earlier, not_yet, same, [&](std::string_view text) {
                      heard.emplace_back(text);
                  }};
    (void)call(asking, kOne);
    CHECK(heard == std::vector<std::string>{"glm 5.1", "red"});
}

TEST_CASE("ask: questions read without the screen", "[agent]") {
    CHECK(questions_text({{.text = "Host?", .options = {"pages", "netlify"}, .why = "deploy"},
                          {.text = "Tone?", .options = {"plain", "bold"}, .why = {}}}) ==
          "1. Host?\n   options: pages (recommended) · netlify\n   why: deploy\n"
          "2. Tone?\n   options: plain (recommended) · bold\n");
    CHECK(questions_text({{.text = "Host?", .options = {"pages (Recommended)", "x"}, .why = {}}}) ==
          "1. Host?\n   options: pages (Recommended) · x\n");
}

TEST_CASE("ask: questions and answers are scrubbed before anyone gets them", "[agent]") {
    FakeAsker asker;
    const auto clean = [](std::string_view) { return std::string{"CLEAN"}; };
    Asking asking{&asker, AskMode::screen, {}, not_yet, clean};
    CHECK_FALSE(call(asking, kOne).result.content.contains("red"));
    CHECK(asker.last.at(0).answer == "CLEAN");
    CHECK(asking.decisions().at(0).answer == "CLEAN");
    Asking stopped{&asker, AskMode::stop, {}, not_yet, clean};
    (void)call(stopped, kOne);
    CHECK(stopped.pending().at(0) ==
          Question{.text = "CLEAN", .options = {"CLEAN", "CLEAN"}, .why = {}});
}
