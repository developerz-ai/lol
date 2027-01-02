#include "lol/ui/format.hpp"
#include "lol/ui/style.hpp"

#include "support/process_state.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <ctime>
#include <initializer_list>
#include <set>
#include <string>

using namespace lol::ui;
using namespace std::chrono_literals;

TEST_CASE("ui format: unknown and zero values", "[ui]") {
    CHECK(show::eta(std::nullopt) == "?");
    CHECK(show::tokens(0) == "0");
    CHECK(show::duration(-5s) == "0s");
    CHECK(show::money(0.0) == "<$0.01");
    CHECK(show::money_short(0.2) == "<$1");
    CHECK(show::money_short(0.5) == "<$1"); // never "$0"
    CHECK(show::money_short(1.0) == "$1");
}

TEST_CASE("ui format: tokens keep at most 3 significant digits", "[ui]") {
    CHECK(show::tokens(950) == "950");
    CHECK(show::tokens(999) == "999");
    CHECK(show::tokens(1000) == "1k");
    CHECK(show::tokens(12'400) == "12.4k");
    CHECK(show::tokens(239'000) == "239k");
    CHECK(show::tokens(239'499) == "239k");
    CHECK(show::tokens(999'950) == "1M"); // rounds up across the unit
    CHECK(show::tokens(2'400'000) == "2.4M");
    CHECK(show::tokens(1'100'000'000) == "1.1B");
    CHECK(show::tokens(3'000'000'000'000) == "3T");
    CHECK(show::tokens(4'500'000'000'000'000) == "4500T"); // no unit past T
}

TEST_CASE("ui format: durations, estimates, money, ago", "[ui]") {
    CHECK(show::duration(45s) == "45s");
    CHECK(show::duration(28min) == "28m");
    CHECK(show::duration(65min) == "1h05m");
    CHECK(show::duration(51h) == "2d03h");
    CHECK(show::eta(40min) == "~40m");
    CHECK(show::eta(10s) == "~1m");
    CHECK(show::eta(70min) == "~1h10m");
    CHECK(show::eta(40min, 10min) == "~40m"); // about that: one number says it
    CHECK(show::eta(40min, 20min) == "20m–1h");
    CHECK(show::eta(39min, 20min) == "19m–1h");
    CHECK(show::eta(5h, 3h) == "2h–8h");
    CHECK(show::eta(20min, 20min) == "<40m"); // it may land any minute
    CHECK(show::eta(0s, 20min) == "<20m");
    CHECK(show::eta(std::nullopt, 20min) == "?");
    CHECK(show::money(0.84) == "$0.84");
    CHECK(show::money(3.1) == "$3.10");
    CHECK(show::money(123.4) == "$123");
    CHECK(show::money(3.1, /*about=*/true) == "~$3.10");
    CHECK(show::money(0.001, /*about=*/true) == "<$0.01"); // that says it: no `~<$0.01`
    CHECK(show::money_short(3.1, /*about=*/true) == "~$3");
    CHECK(show::money_short(0.1, /*about=*/true) == "<$1");
    CHECK(show::money_short(3.1) == "$3");
    CHECK(show::ago(30s) == "just now");
    CHECK(show::ago(12min) == "12 min ago");
    CHECK(show::ago(3h) == "3 h ago");
    CHECK(show::ago(30h) == "yesterday");
    CHECK(show::ago(50h) == "2 days ago");
}

TEST_CASE("ui style: colour follows the TTY, NO_COLOR and TERM", "[ui]") {
    CHECK_FALSE(color_enabled(false, nullptr, "xterm"));
    CHECK_FALSE(color_enabled(true, "1", "xterm"));
    CHECK_FALSE(color_enabled(true, nullptr, "dumb"));
    CHECK(color_enabled(true, "", "xterm")); // NO_COLOR set but empty does not count
    CHECK(color_enabled(true, nullptr, nullptr));
    CHECK(Style{}.paint(Tone::bold, "x") == "x");
    CHECK(Style{.color = true}.paint(Tone::bold, "x") == "\x1b[1mx\x1b[22m");
}

TEST_CASE("ui style: each agent keeps one colour, main none, NO_COLOR none", "[ui]") {
    const Style color{.color = true};
    CHECK(color.agent("main") == "main");
    CHECK(Style{}.agent("worker:api") == "worker:api");
    CHECK(color.agent("worker:api") == color.agent("worker:api"));
    CHECK(color.agent("worker:api").starts_with("\x1b[3"));
    CHECK_FALSE(color.agent("worker:api").starts_with("\x1b[31m")); // red is for failures
    // Pinned, so a run tomorrow paints it the same: FNV-1a of the name.
    CHECK(color.agent("worker:api") == Style{.color = true}.agent("worker:api"));
    std::set<std::string> seen;
    for (const auto* name :
         {"worker:a", "worker:b", "worker:c", "explore:1", "explore:2", "plan"}) {
        seen.insert(color.agent(name).substr(0, 5));
    }
    CHECK(seen.size() > 2); // names spread over the colours
}

TEST_CASE("ui format: a model ref shortens to its last part", "[ui]") {
    CHECK(show::model("openrouter/anthropic/claude-opus-5") == "claude-opus-5");
    CHECK(show::model("work/mar/glm-5.4") == "glm-5.4");
    CHECK(show::model("glm") == "glm");
    CHECK(show::model("").empty());
    CHECK(show::model("trailing/").empty());
}

TEST_CASE("ui format: a price per million tokens", "[ui]") {
    CHECK(show::price(0) == "$0");
    CHECK(show::price(0.0002) == "<$0.001");
    CHECK(show::price(0.035) == "$0.035");
    CHECK(show::price(0.05) == "$0.05");
    CHECK(show::price(0.6) == "$0.60");
    CHECK(show::price(2.5) == "$2.50");
    CHECK(show::price(2.9999999) == "$3"); // a sum of parts per token
    CHECK(show::price(1.2495) == "$1.25");
    CHECK(show::price(15) == "$15");
    CHECK(show::price(150) == "$150");
}

TEST_CASE("ui format: a time ahead says its day when it is not today", "[ui]") {
    const auto at = [](int month, int day, int hour, int minute) {
        std::tm tm{};
        tm.tm_year = 126;
        tm.tm_mon = month - 1;
        tm.tm_mday = day;
        tm.tm_hour = hour;
        tm.tm_min = minute;
        tm.tm_isdst = -1;
        return std::chrono::system_clock::from_time_t(std::mktime(&tm));
    };
    const auto now = at(12, 24, 9, 30);
    CHECK(show::day_hm(at(12, 24, 14, 5), now) == "14:05");
    CHECK(show::day_hm(at(12, 25, 0, 10), now) == "tomorrow 00:10");
    CHECK(show::day_hm(at(12, 28, 9, 0), now) == "Mon 09:00");
    CHECK(show::day_hm(at(12, 31, 9, 0), now) == "Dec 31 09:00"); // a Thursday, as today
    CHECK(show::day_hm(at(12, 23, 9, 0), now) == "Dec 23 09:00");
    CHECK(show::day_hm(at(12, 3, 9, 0), now) == "Dec 3 09:00"); // no gap where a digit is missing
}

TEST_CASE("ui format: facts that do not fit go whole, from the end", "[ui]") {
    CHECK(show::whole_facts("2 of 2 ready · 5h 38% used", 60) == "2 of 2 ready · 5h 38% used");
    CHECK(show::whole_facts("2 of 2 ready · 5h 38% used", 25) == "2 of 2 ready");
    CHECK(show::whole_facts("2 of 2 ready · 5h 38% used", 11).empty());
    CHECK(show::whole_facts("", 5).empty());
    CHECK(show::one_line("a\nb\x1b[2Jc") == "a bc");
}

TEST_CASE("ui format: a day starts at the user's midnight, also when the clocks change", "[ui]") {
    struct Retzset {
        Retzset() = default;
        Retzset(const Retzset&) = delete;
        Retzset& operator=(const Retzset&) = delete;
        Retzset(Retzset&&) = delete;
        Retzset& operator=(Retzset&&) = delete;

        ~Retzset() { ::tzset(); }
    } const retzset; // declared before the guards: re-reads TZ after them

    using std::chrono::sys_days;
    using std::chrono::year;
    {
        const lol::test::ScopedEnv new_york{{"TZ", "EST5EDT,M3.2.0,M11.1.0"}};
        ::tzset();
        // Ten in the evening there is the next day's 02:00 in UTC.
        CHECK(show::day_start(sys_days{year{2026} / 7 / 1} + 2h) ==
              sys_days{year{2026} / 6 / 30} + 4h);
        // Noon of a day that began an hour closer to it, and of one an hour further away.
        CHECK(show::day_start(sys_days{year{2026} / 3 / 8} + 16h) ==
              sys_days{year{2026} / 3 / 8} + 5h);
        CHECK(show::day_start(sys_days{year{2026} / 11 / 1} + 17h) ==
              sys_days{year{2026} / 11 / 1} + 4h);
    }
    {
        // In Cairo the clocks go from 24:00 to 01:00: that day has no midnight.
        const lol::test::ScopedEnv cairo{{"TZ", "EET-2EEST,M4.5.5/0,M10.5.4/24"}};
        ::tzset();
        CHECK(show::day_start(sys_days{year{2026} / 4 / 24} + 10h) ==
              sys_days{year{2026} / 4 / 23} + 22h);
    }
    {
        // In Havana they go from 01:00 back to 00:00: that day has two, and begins with the first.
        const lol::test::ScopedEnv havana{{"TZ", "CST5CDT,M3.2.0/0,M11.1.0/1"}};
        ::tzset();
        const sys_days change{year{2026} / 11 / 1};
        for (const std::chrono::minutes at : std::initializer_list<std::chrono::minutes>{
                 4h, 4h + 30min, 5h, 5h + 30min, 17h, 28h + 59min}) {
            CAPTURE(at.count());
            CHECK(show::day_start(change + at) == change + 4h);
        }
        CHECK(show::day_start(change + 29h) == change + 29h);
        CHECK(show::day_start(change + 3h) == change - 20h);
    }
    {
        // From 00:30 back to 23:30, as St. John's once did: the day begins, ends and begins again.
        const lol::test::ScopedEnv twice{{"TZ", "STD0DST,M3.2.0,M11.1.0/0:30"}};
        ::tzset();
        const auto first = sys_days{year{2026} / 10 / 31} + 23h;
        for (const auto later : {0min, 10min, 90min, 780min}) {
            CHECK(show::day_start(first + later) == first);
        }
        CHECK(show::day_start(first + 45min) == first - 24h); // it is the day before once more
    }
    {
        // Half an hour, from 23:30 to 00:30, of a zone that there is not: the day has neither of
        // the two midnights that its offsets give.
        const lol::test::ScopedEnv half{{"TZ", "AAA-2BBB-3,J100/23:30,J300/3"}};
        ::tzset();
        const auto change = sys_days{year{2026} / 4 / 10} + 21h + 30min;
        CHECK(show::day_start(change + 10h) == change);
        CHECK(show::day_start(change) == change);
        CHECK(show::day_start(change - 1s) == sys_days{year{2026} / 4 / 9} + 22h);
    }
    {
        // In Nuuk they go from 23:00 to 24:00, and from 24:00 back to 23:00. The first by its day
        // in 2026: a Mac does not read `M3.5.0/-1`, the evening before a Sunday, and takes UTC.
        const lol::test::ScopedEnv nuuk{{"TZ", "WGT2WGST,J87/23,M10.5.0/0"}};
        ::tzset();
        CHECK(show::day_start(sys_days{year{2026} / 3 / 29} + 12h) ==
              sys_days{year{2026} / 3 / 29} + 1h);
        CHECK(show::day_start(sys_days{year{2026} / 10 / 25} + 12h) ==
              sys_days{year{2026} / 10 / 25} + 2h);
        CHECK(show::day_start(sys_days{year{2026} / 10 / 25} + 1h + 30min) ==
              sys_days{year{2026} / 10 / 24} + 1h);
    }
}
