#include "lol/app/json_events.hpp"
#include "lol/app/observers.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/ui/pulse.hpp"
#include "lol/ui/report.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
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

TEST_CASE("app: --json events have the contract shapes", "[app]") {
    Sink s;
    s.events.session(
        "s1", {.main = "m", .worker = {"w1", "w2"}, .explore = "e", .judge = "j", .plan = "p"});
    auto e = s.last();
    CHECK(e.at("t").as_string() == "session");
    CHECK(e.at("models").at("worker").as_array().size() == 2);
    CHECK(e.at("models").at("plan").as_string() == "p");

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
    CHECK(e.at("eta_range_s").is_null());
    CHECK_FALSE(e.contains("cost_estimated"));
    s.events.status({.cost_usd = 0.5, .cost_estimated = true, .eta_s = 600, .eta_range_s = 300});
    e = s.last();
    CHECK(e.at("cost_estimated").as_bool());
    CHECK(e.at("eta_range_s").as_int64() == 300);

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
    CHECK_FALSE(e.contains("wait"));
    s.events.judge(false, {"the suite's result"}, true);
    CHECK(s.last().at("wait").as_bool());

    s.events.done(0, "Changed: x");
    e = s.last();
    CHECK(e.at("t").as_string() == "done");
    CHECK(e.at("exit").as_int64() == 0);
    CHECK_FALSE(e.contains("continue")); // there is nothing to go on with
    s.events.done(1, "stopped by SIGTERM", "lol -p --resume=id:8 --json");
    CHECK(s.last().at("continue").as_string() == "lol -p --resume=id:8 --json");
    CHECK_FALSE(s.last().contains("measured")); // it never began
}

TEST_CASE("app: a PR closed without a merge is not open in the pulse event", "[app]") {
    lol::ui::PulseSnapshot state;
    state.prs = {{.number = 4, .state = "open"},
                 {.number = 5, .state = "merged"},
                 {.number = 6, .state = "closed"},
                 {.number = 7, .state = "asked to merge"}};
    const auto pulse = lol::app::pulse_of({}, state);
    CHECK(pulse.prs_merged == 1);
    CHECK(pulse.prs_open == 2);
}

TEST_CASE("app: the done event has what lol measured of the run, and what nobody knows", "[app]") {
    Sink s;
    lol::ui::Report report{
        .elapsed = std::chrono::seconds{90},
        .tokens = 1200,
        .tokens_subs = 200,
        .verified = {"TOKEN=sk-secret make test"},
        .failed = {"make lint (exit 2)"},
        .prs = {{.number = 7, .state = "merged", .url = "https://github.com/o/r/pull/7"},
                {.number = 3, .state = "open", .repo = "team/lib", .title = "Pin the parser"}},
        .unknown = {"make e2e (result hidden: make e2e || true)"}};
    s.events.done(0, "ok", {}, &report);
    CHECK_FALSE(s.lines.back().contains("sk-secret"));
    const auto done = s.last();
    CHECK(done.at("measured") == boost::json::parse(R"j({
        "elapsed_s": 90, "tokens": 1200, "tokens_subs": 200, "cost_usd": null,
        "verified": ["TOKEN=«redacted» make test"], "failed": ["make lint (exit 2)"],
        "unknown": ["make e2e (result hidden: make e2e || true)"],
        "prs": [{"number": 7, "state": "merged", "url": "https://github.com/o/r/pull/7"},
                {"number": 3, "state": "open", "title": "Pin the parser", "repo": "team/lib"}]})j"));
    report.cost = {.usd = 0.5, .estimated = true};
    s.events.done(0, "ok", {}, &report);
    CHECK(s.last().at("measured").at("cost_usd").as_double() == 0.5);
    CHECK(s.last().at("measured").at("cost_estimated").as_bool());
    CHECK_FALSE(s.last().at("measured").as_object().contains("timings"));
    report.timings = {"KEY=sk-secret python3 report.py 34 s → 0.2 s"};
    s.events.done(0, "ok", {}, &report);
    CHECK(s.last().at("measured").at("timings") ==
          boost::json::parse(R"(["KEY=«redacted» python3 report.py 34 s → 0.2 s"])"));
}

TEST_CASE("app: a --json line is UTF-8 whatever bytes come in", "[app]") {
    Sink s;
    const std::string bad =
        "a\xe2\x86|\x92|\xff\xc0\xaf|\xed\xa0\x80|\xf4\x90\x80\x80|→é🙂|\xf0\x9f";
    const auto clean = [&] {
        boost::system::error_code ec;
        const auto line = boost::json::parse(s.lines.back(), ec); // refuses what is not UTF-8
        INFO(s.lines.back());
        CHECK_FALSE(ec);
        CHECK(s.lines.back().contains("→é🙂"));
        CHECK(s.lines.back().contains("\xEF\xBF\xBD"));
    };
    s.events.text("main", bad);
    clean();
    CHECK(s.last().at("delta").as_string() ==
          "a\uFFFD\uFFFD|\uFFFD|\uFFFD\uFFFD\uFFFD|\uFFFD\uFFFD\uFFFD|"
          "\uFFFD\uFFFD\uFFFD\uFFFD|→é🙂|\uFFFD\uFFFD");
    s.events.tool("main", "t", "bash", boost::json::object{{bad, bad}});
    clean();
    s.events.tool_result("main", "t", true, bad);
    clean();
    s.events.notice(bad);
    clean();
    s.events.park({.model = bad, .stand_in = bad, .accounts = bad});
    clean();
    s.events.judge(false, {bad});
    clean();
    s.events.done(0, bad);
    clean();
}

TEST_CASE("app: argument names that differ only in broken bytes stay two in --json", "[app]") {
    Sink s;
    s.events.tool("main", "t", "x", boost::json::object{{"k\xfe", 1}, {"k\xff", 2}});
    CHECK(s.last().at("args").as_object().size() == 2);
}

TEST_CASE("app: a character the provider splits over two deltas reaches --json whole", "[app]") {
    const std::string text = "calc.py → 2 functions — done 🙂";
    const lol::config::Scrubber scrubber{std::vector<std::string>{"Zq9wErTy7uIoPa5s"}};
    for (std::size_t cut = 0; cut <= text.size(); ++cut) {
        Sink s;
        lol::app::JsonObserver json{s.events};
        lol::app::Fanout fanout;
        fanout.scrub_with(scrubber);
        fanout.add(json);
        fanout.on_text("main", std::string_view{text}.substr(0, cut));
        fanout.on_text("main", std::string_view{text}.substr(cut));
        fanout.finish_text("main");
        std::string got;
        for (const auto& line : s.lines) {
            got += boost::json::parse(line).at("delta").as_string();
        }
        CHECK(got == text);
    }
}

TEST_CASE("app: every bill is one usage event, under the agent only when it bought its reply",
          "[app]") {
    Sink s;
    lol::app::JsonObserver json{s.events};
    lol::app::Ledger ledger(std::nullopt, {}, {});
    ledger.tell([&json](const auto& bill) { json.on_spent(bill); });
    const auto buy = [&ledger](std::string agent, std::string model, std::int64_t out, bool cut) {
        ledger.on_usage({.agent = std::move(agent),
                         .provider = "p",
                         .model = std::move(model),
                         .usage = {.in = 10, .out = out, .cache_read = 3, .cache_write = 2},
                         .cost_usd = static_cast<double>(out),
                         .estimated = cut});
        return lol::provider::Usage{.in = 10, .out = out, .cache_read = 3, .cache_write = 2};
    };
    const auto bought = [&s] {
        std::string out;
        for (const auto& line : std::exchange(s.lines, {})) {
            const auto e = boost::json::parse(line).as_object();
            if (e.at("t").as_string() == "usage") {
                out += std::format("{} {} {}{}; ",
                                   std::string_view{e.at("agent").as_string()},
                                   std::string_view{e.at("model").as_string()},
                                   e.at("cost_usd").as_double(),
                                   e.contains("cost_estimated") ? "~" : "");
            }
        }
        return out;
    };
    (void)buy("main", "a", 1, true); // cut off: the reply is asked again
    json.on_restart("main");
    CHECK(bought().empty()); // a `usage` of main's here would end the text that is void
    json.on_usage("main", "p/a", buy("main", "a", 2, false));
    CHECK(bought() == "lol p/a 1~; main p/a 2; ");
    (void)buy("judge", "j", 4, false);
    (void)buy("pulse", "s", 5, false);
    (void)buy("", "s", 6, false); // a page read for the web tool
    CHECK(bought() == "judge p/j 4; pulse p/s 5; lol p/s 6; ");
    (void)buy("main", "s", 7, false); // a summary
    json.on_usage("worker:x", "p/w", buy("worker:x", "w", 8, false));
    CHECK(bought() == "worker:x p/w 8; ");
    (void)buy("worker:x", "w", 9, true); // stopped
    json.on_agent("worker:x", "worker", lol::agent::AgentPhase::failed, "p/w", {});
    CHECK(bought() == "lol p/w 9~; ");
    (void)buy("main", "a", 10, false); // the reply that reached --max-cost
    json.settle();
    CHECK(bought() == "lol p/s 7; lol p/a 10; ");
    json.settle();
    CHECK(bought().empty());
    CHECK(ledger.totals().cost_usd == 1 + 2 + 4 + 5 + 6 + 7 + 8 + 9 + 10);
}

TEST_CASE("app: a command that waits for a heavy slot is told by --json, by the screen in words",
          "[app]") {
    using boost::json::parse;
    using lol::app::queue_line;
    using lol::tools::HeavyWait;
    Sink s;
    lol::app::JsonObserver json(s.events);
    lol::app::Fanout fanout;
    const std::vector<std::string> keys{"acme-live-key-0123456789"};
    const lol::config::Scrubber scrubber(keys);
    fanout.scrub_with(scrubber);
    fanout.add(json);
    const HeavyWait wait{
        .holder = "T=acme-live-key-0123456789 make", .repo = "/home/me/api", .ahead = 2};
    fanout.on_queue("worker:a", "make test", wait, true);
    CHECK(s.last() == parse(R"({"t":"queue","agent":"worker:a","command":"make test","ahead":2,
                               "holder":"T=«redacted» make","repo":"/home/me/api"})"));
    fanout.on_queue("worker:a", "make test", wait, false);
    CHECK(s.last() == parse(R"({"t":"queue_over","agent":"worker:a","command":"make test"})"));
    fanout.on_queue("main", "make", {}, true); // who has the slot is not known
    CHECK(s.last() == parse(R"({"t":"queue","agent":"main","command":"make","ahead":0})"));

    CHECK(queue_line("make test", {.holder = "bin/check", .repo = "/home/me/api", .ahead = 2}) ==
          "`make test` waits for a heavy slot: `bin/check` in api has it, 2 more wait before it");
    CHECK(queue_line("make test", {.holder = "bin/check", .repo = {}, .ahead = 1}) ==
          "`make test` waits for a heavy slot: `bin/check` has it, 1 more waits before it");
    CHECK(queue_line("make test", {}) == "`make test` waits for a heavy slot");
}

TEST_CASE("app: a compaction is one --json event with the tokens before and after", "[app]") {
    Sink s;
    s.events.compact("worker:sk-secret", 182'000, 21'500);
    const auto e = s.last();
    CHECK(e.at("t").as_string() == "compact");
    CHECK(e.at("agent").as_string() == "worker:«redacted»"); // names pass the scrubber too
    CHECK(e.at("before").as_int64() == 182'000);
    CHECK(e.at("after").as_int64() == 21'500);
}

TEST_CASE("app: a run that stopped to ask sends its questions and how to answer them", "[app]") {
    Sink s;
    s.events.ask({{.q = "Which host?", .options = {"Pages", "Netlify"}, .why = "the deploy job"},
                  {.q = "Key sk-secret?", .options = {"a", "b"}}},
                 "lol -p --resume=id:8 -- '<answers>'");
    const auto e = s.last();
    CHECK(e.at("t").as_string() == "ask");
    CHECK(e.at("continue").as_string() == "lol -p --resume=id:8 -- '<answers>'");
    const auto& questions = e.at("questions").as_array();
    REQUIRE(questions.size() == 2);
    CHECK(questions[0].at("q").as_string() == "Which host?");
    CHECK(questions[0].at("options").as_array()[0].as_string() == "Pages");
    CHECK(questions[0].at("why").as_string() == "the deploy job");
    CHECK_FALSE(questions[1].as_object().contains("why"));
    CHECK_FALSE(s.lines.back().contains("sk-secret"));
}
