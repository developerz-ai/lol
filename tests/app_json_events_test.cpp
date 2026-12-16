#include "lol/app/json_events.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using lol::app::JsonEvents;

namespace {

struct Sink {
    std::vector<std::string> lines;
    JsonEvents events{[this](std::string_view s) {
                          lines.emplace_back(s);
                          return true;
                      },
                      [](std::string_view s) {
                          std::string out{s};
                          for (auto at = out.find("sk-secret"); at != std::string::npos;
                               at = out.find("sk-secret")) {
                              out.replace(at, 9, "«redacted»");
                          }
                          return out;
                      }};

    [[nodiscard]] boost::json::object last() const {
        REQUIRE(!lines.empty());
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
    CHECK_FALSE(s.lines.back().contains("sk-secret"));
    const auto e = s.last();
    CHECK(e.at("args").at("command").as_string() == "curl -H «redacted» x");
    CHECK(e.at("args").at("n").as_array()[0].as_int64() == 1);
    s.events.text("main", "key sk-secret");
    CHECK_FALSE(s.lines.back().contains("sk-secret"));
}

TEST_CASE("app: --json never writes a key held in an object key, at any depth", "[app]") {
    Sink s;
    s.events.tool(
        "main",
        "t1",
        "mcp__x__call",
        boost::json::parse(
            R"({"sk-secret":1,"nested":{"auth":{"sk-secret":"v"}},"list":[{"sk-secret":2}]})"));
    CHECK_FALSE(s.lines.back().contains("sk-secret"));
    const auto args = s.last().at("args").as_object();
    CHECK(args.at("«redacted»").as_int64() == 1);
    CHECK(args.at("nested").at("auth").at("«redacted»").as_string() == "v");
    CHECK(args.at("list").as_array()[0].at("«redacted»").as_int64() == 2);
}

TEST_CASE("app: two keys that scrub alike both survive, the later one suffixed", "[app]") {
    Sink s;
    s.events.tool("main",
                  "t1",
                  "x",
                  boost::json::parse(R"({"sk-secret":1,"«redacted»":2,"«redacted»#2":3})"));
    const auto args = s.last().at("args").as_object();
    CHECK(args.size() == 3);
    CHECK_FALSE(s.lines.back().contains("sk-secret"));
    // Every value is kept; none overwrote another.
    std::vector<std::int64_t> values;
    for (const auto& [k, v] : args) {
        values.push_back(v.as_int64());
    }
    std::ranges::sort(values);
    CHECK(values == std::vector<std::int64_t>{1, 2, 3});
}

TEST_CASE("app: a --json line that cannot be written marks the stream failed", "[app]") {
    int calls = 0;
    JsonEvents events{[&calls](std::string_view) {
                          ++calls;
                          return false;
                      },
                      [](std::string_view s) { return std::string{s}; }};
    CHECK_FALSE(events.failed());
    events.done(0, "ok");
    CHECK(calls == 1);
    CHECK(events.failed());
}

TEST_CASE("app: --json to /dev/full reports the failed write", "[app]") {
    struct Close {
        void operator()(std::FILE* f) const noexcept {
            std::fclose(f);
        } // NOLINT(cert-err33-c,bugprone-unused-return-value): the stream already failed
    };

    const std::unique_ptr<std::FILE, Close> full(std::fopen("/dev/full", "w"));
    if (!full) {
        SKIP("no /dev/full");
    }
    JsonEvents events{JsonEvents::to(full.get()),
                      [](std::string_view s) { return std::string{s}; }};
    events.done(0, "ok");
    CHECK(events.failed());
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
                     .prs_opened = 3,
                     .done_items = 2,
                     .total_items = 5});
    e = s.last();
    CHECK(e.at("prs").as_array()[1].as_int64() == 3);
    CHECK(e.at("progress").as_array()[0].as_int64() == 2);
    CHECK(e.at("eta_s").is_null());

    s.events.pulse({.done = {"net merged (#12)", "config green"},
                    .now = {"provider"},
                    .next = {},
                    .eta_s = 2700,
                    .eta_range_s = std::nullopt,
                    .prs_merged = 1,
                    .prs_open = 0});
    e = s.last();
    CHECK(e.at("t").as_string() == "pulse");
    CHECK(e.at("done").as_array().size() == 2);
    CHECK(e.at("next").as_array().empty());
    CHECK(e.at("eta_s").as_int64() == 2700);
    CHECK(e.at("eta_range_s").is_null());
    CHECK(e.at("prs").at("merged").as_int64() == 1);

    s.events.judge(false, {"run the test"});
    e = s.last();
    CHECK(e.at("verdict").as_string() == "not_met");
    CHECK(e.at("gaps").as_array().size() == 1);

    s.events.done(0, "Changed: x");
    e = s.last();
    CHECK(e.at("t").as_string() == "done");
    CHECK(e.at("exit").as_int64() == 0);
}
