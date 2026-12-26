#include "lol/ui/sources.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <limits>
#include <string>
#include <vector>

using namespace lol::ui;

namespace {

// Local time on a day of December 2026, whatever the zone.
std::chrono::system_clock::time_point at(int day, int hour, int minute) {
    std::tm tm{};
    tm.tm_year = 126;
    tm.tm_mon = 11;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_isdst = -1;
    return std::chrono::system_clock::from_time_t(std::mktime(&tm));
}

std::chrono::system_clock::time_point now() {
    return at(24, 9, 30);
}

std::vector<SourceFacts> pool() {
    return {{.id = "zai",
             .billing = "subscription",
             .accounts = 1,
             .cooling = 1,
             .back_at = at(24, 13, 13)},
            {.id = "openrouter",
             .billing = "metered",
             .accounts = 2,
             .ready = 2,
             .tokens_today = 900'000,
             .cost_today = 3.1},
            {.id = "openai-oauth",
             .billing = "subscription",
             .accounts = 2,
             .ready = 2,
             .windows = {{.name = "five_hour", .used = 0.38, .resets_at = at(24, 14, 5)},
                         {.name = "seven_day", .used = 0.61, .resets_at = at(28, 9, 0)}},
             .tokens_today = 1'240'000,
             .cost_today = 6.2},
            {.id = "openai-compatible",
             .billing = "metered",
             .accounts = 3,
             .ready = 1,
             .exhausted = 1,
             .needs_login = 1},
            {.id = "cerebras", .billing = "free", .accounts = 1, .ready = 1}};
}

} // namespace

TEST_CASE("ui sources: nothing known is nothing said", "[ui]") {
    CHECK(source_state({}, now()).empty());
    CHECK(source_rows({}, now(), 80, Style{}).empty());
    CHECK(source_state({.accounts = 1, .cooling = 1}, now()) == "cooling");
    CHECK(source_state({.accounts = 1, .cooling = 1, .back_at = at(24, 9, 0)}, now()) == "cooling");
    CHECK(source_state(
              {.accounts = 1,
               .ready = 1,
               .windows = {{.name = "five_hour", .used = std::numeric_limits<double>::quiet_NaN()},
                           {.name = "seven_day", .used = -1}}},
              now()) == "ready");
    const std::vector<SourceFacts> bare{{.id = "local"}};
    CHECK(source_rows(bare, now(), 80, Style{}) == std::vector<std::string>{" pool", "   local"});
}

TEST_CASE("ui sources: accounts that serve nothing say why", "[ui]") {
    CHECK(source_state({.accounts = 1, .needs_login = 1}, now()) == "needs login");
    CHECK(source_state({.accounts = 2, .needs_login = 2}, now()) == "needs login");
    CHECK(source_state({.accounts = 1, .exhausted = 1}, now()) == "out of credit");
    CHECK(source_state({.accounts = 1, .disabled = 1}, now()) == "disabled");
    CHECK(source_state({.accounts = 1, .cooling = 1, .back_at = at(24, 13, 13)}, now()) ==
          "cooling until 13:13");
    CHECK(source_state({.accounts = 1, .cooling = 1, .back_at = at(26, 21, 58)}, now()) ==
          "cooling until Sat 21:58");
    CHECK(source_state({.accounts = 6,
                        .ready = 1,
                        .cooling = 2,
                        .exhausted = 1,
                        .needs_login = 2,
                        .back_at = at(25, 1, 0)},
                       now()) ==
          "1 of 6 ready · 2 need login · 1 out of credit · 2 cooling, first back tomorrow 01:00");
    CHECK(source_state({.accounts = 3, .cooling = 1, .needs_login = 2}, now()) ==
          "0 of 3 ready · 2 need login · 1 cooling");
}

TEST_CASE("ui sources: what is left and what was used", "[ui]") {
    const auto all = pool();
    CHECK(source_state(all[2], now()) ==
          "2 of 2 ready · 5h 38% used, resets 14:05 · week 61% · 1.2M tok today");
    CHECK(source_state(all[1], now()) == "2 of 2 ready · $3.10 today");
    CHECK(source_state({.accounts = 1, .ready = 1, .tokens_today = 1'200'000, .cost_today = 0.0},
                       now()) == "ready · 1.2M tok today");
    // A window that is nearly spent comes first, with its reset, whichever it is.
    CHECK(source_state(
              {.accounts = 1,
               .ready = 1,
               .windows = {{.name = "five_hour", .used = 0.1, .resets_at = at(24, 14, 5)},
                           {.name = "seven_day_opus", .used = 0.996, .resets_at = at(28, 9, 0)},
                           {.name = "lunar\nmonth", .used = 1.2}}},
              now()) == "ready · Opus week 99% used, resets Mon 09:00 · lunar month 100% · 5h 10%");
}

TEST_CASE("ui sources: a budget says what is left of it in money, else its share", "[ui]") {
    SourceFacts key{.accounts = 1,
                    .ready = 1,
                    .windows = {{.name = "spend_limit", .used = 0.07, .resets_at = at(31, 23, 0)}}};
    CHECK(source_state(key, now()) == "ready · spend limit 7% used, resets 31 Dec");
    auto& budget = key.windows.front();
    budget.limit_usd = 200;
    CHECK(source_state(key, now()).contains("7% used")); // half of it says nothing
    budget.left_usd = 185.07;
    CHECK(source_state(key, now()) == "$185 of $200 left, resets 31 Dec");
    budget.left_usd = 3.1;
    budget.limit_usd = 12.5;
    budget.resets_at = at(25, 1, 0);
    CHECK(source_state(key, now()) == "$3.10 of $12.50 left, resets tomorrow 01:00");
    budget.left_usd = 0;
    budget.resets_at.reset();
    CHECK(source_state(key, now()) == "ready · $0 of $12.50 left");
    budget.left_usd = 3.1;
    key.accounts = 2;
    CHECK(source_state(key, now()) == "1 of 2 ready · $3.10 of $12.50 left");
    const std::vector<SourceFacts> usage{key};
    CHECK(source_rows(usage, now(), 80, Style{}).back().contains("$3.10 of $12.50 left"));
}

TEST_CASE("ui sources: a source has the name people know, an unknown one its id", "[ui]") {
    CHECK(source_name("openai-oauth") == "ChatGPT");
    CHECK(source_name("anthropic-oauth") == "Claude");
    CHECK(source_name("zai") == "z.ai");
    CHECK(source_name("acme-llm") == "acme-llm");
    CHECK(source_name("").empty());
}

TEST_CASE("ui sources: the pool as rows", "[ui]") {
    const auto all = pool();
    std::string out;
    for (const auto width : {20UZ, 60UZ, 80UZ, 120UZ}) {
        out += test::joined(source_rows(all, now(), width, Style{}));
        out += '\n';
    }
    out += test::joined(source_rows(all, now(), 120, Style{.color = true}));
    test::check_golden("sources", out);
}

TEST_CASE("ui sources: at any width no row is too wide and no fact is lost", "[ui]") {
    auto all = pool();
    all.push_back({.id = "a\x1b[2J\nvery-long-name-of-a-provider-nobody-has",
                   .billing = "pre\x1b]2;x\apaid",
                   .accounts = 4,
                   .ready = 2,
                   .disabled = 2});
    for (std::size_t width = 20; width <= 200; ++width) {
        std::string plain;
        for (const auto& row : source_rows(all, now(), width, Style{.color = true})) {
            INFO(width << ": " << test::visible(row));
            CHECK(text::width(row) <= width);
            CHECK_FALSE(row.contains("\x1b[2J"));
            CHECK(row.find_first_of("\r\n\a") == std::string::npos);
            for (const char c : text::strip_ansi(row)) {
                plain += c == ' ' ? std::string{} : std::string{c};
            }
        }
        INFO(plain);
        for (const auto* fact : {"5h38%used,resets14:05",
                                 "week61%",
                                 "1.2Mtoktoday",
                                 "$3.10today",
                                 "coolinguntil13:13"}) {
            CHECK(plain.contains(fact));
        }
    }
}

TEST_CASE("ui sources: whose accounts serve a model, in a word", "[ui]") {
    CHECK(served_by("subscription", "anthropic-oauth") == "sub");
    CHECK(served_by("metered", "openrouter") == "openrouter");
    CHECK(served_by("metered", "") == "api");
    CHECK(served_by("free", "openrouter") == "free");
    CHECK(served_by("", "") == ""); // no gateway
}
