#include "lol/app/json_events.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using lol::app::JsonEvents;

namespace {

struct Sink {
    std::vector<std::string> lines;
    JsonEvents events{[this](std::string_view s) { lines.emplace_back(s); },
                      [](std::string_view s) {
                          std::string out{s};
                          for (auto at = out.find("sk-secret"); at != std::string::npos;
                               at = out.find("sk-secret")) {
                              out.replace(at, 9, "«redacted»");
                          }
                          return out;
                      }};

    [[nodiscard]] boost::json::object last() const {
        REQUIRE_FALSE(lines.empty());
        REQUIRE(lines.back().ends_with('\n'));
        return boost::json::parse(lines.back()).as_object();
    }
};

} // namespace

TEST_CASE("app: --json events never carry a key, even inside tool args", "[app]") {
    Sink s;
    s.events.tool("main",
                  "t1",
                  "bash",
                  boost::json::parse(R"({"command":"curl -H sk-secret x","n":[1,"sk-secret"]})"));
    CHECK(s.lines.back().find("sk-secret") == std::string::npos);
    const auto e = s.last();
    CHECK(e.at("args").at("command").as_string() == "curl -H «redacted» x");
    CHECK(e.at("args").at("n").as_array()[0].as_int64() == 1);
    s.events.text("main", "key sk-secret");
    CHECK(s.lines.back().find("sk-secret") == std::string::npos);
}

TEST_CASE("app: --json events have the contract shapes", "[app]") {
    Sink s;
    s.events.session("s1", {.main = "m", .worker = {"w1", "w2"}, .explore = "e", .judge = "j"});
    auto e = s.last();
    CHECK(e.at("t").as_string() == "session");
    CHECK(e.at("models").at("worker").as_array().size() == 2);

    s.events.tool_result("main", "t1", true, "exit=0 (812 ms)");
    e = s.last();
    CHECK(e.at("t").as_string() == "tool_result");
    CHECK(e.at("ok").as_bool());

    s.events.agent("a1", "worker", false, {"src/x.cpp"}, "m");
    CHECK(s.last().at("state").as_string() == "start");

    s.events.usage({.agent = "main",
                    .model = "m",
                    .in = 10,
                    .out = 2,
                    .cache_read = 1,
                    .cost_usd = std::nullopt});
    e = s.last();
    CHECK(e.at("cost_usd").is_null()); // unpriced is null, never 0
    CHECK(e.at("in").as_int64() == 10);

    s.events.status({.tokens = 12,
                     .tokens_subs = 0,
                     .cost_usd = 0.5,
                     .eta_s = std::nullopt,
                     .prs_merged = 1,
                     .prs_planned = 3,
                     .done_items = 2,
                     .total_items = 5});
    e = s.last();
    CHECK(e.at("prs").as_array()[1].as_int64() == 3);
    CHECK(e.at("progress").as_array()[0].as_int64() == 2);
    CHECK(e.at("eta_s").is_null());

    s.events.judge(false, {"run the test"});
    e = s.last();
    CHECK(e.at("verdict").as_string() == "not_met");
    CHECK(e.at("gaps").as_array().size() == 1);

    s.events.done(0, "Changed: x");
    e = s.last();
    CHECK(e.at("t").as_string() == "done");
    CHECK(e.at("exit").as_int64() == 0);
}
