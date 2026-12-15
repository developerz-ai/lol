#include "lol/ui/format.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::ui;
using namespace std::chrono_literals;

TEST_CASE("ui format: unknown and zero values", "[ui]") {
    CHECK(show::eta(std::nullopt) == "?");
    CHECK(show::tokens(0) == "0");
    CHECK(show::duration(-5s) == "0s");
    CHECK(show::money(0.0) == "<$0.01");
    CHECK(show::money_short(0.2) == "<$1");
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
    CHECK(show::money(0.84) == "$0.84");
    CHECK(show::money(3.1) == "$3.10");
    CHECK(show::money(123.4) == "$123");
    CHECK(show::money_short(3.1) == "$3");
    CHECK(show::ago(30s) == "just now");
    CHECK(show::ago(12min) == "12 min ago");
    CHECK(show::ago(3h) == "3 h ago");
    CHECK(show::ago(30h) == "yesterday");
    CHECK(show::ago(50h) == "2 days ago");
}

TEST_CASE("ui format: log line anatomy", "[ui]") {
    const show::LogLine line{.model = "kimi-k3",
                             .agent = "worker:src/net",
                             .step = "3/5",
                             .time = "21:47:03",
                             .text = "bash ctest -R sse"};
    CHECK(show::log_line(line, Style{}) ==
          "[kimi-k3 worker:src/net 3/5 21:47:03] bash ctest -R sse");
    CHECK(show::log_line(line, Style{.color = true}) ==
          "[kimi-k3 \x1b[36mworker:src/net\x1b[39m \x1b[35m3/5\x1b[39m \x1b[2m21:47:03\x1b[22m] "
          "bash ctest -R sse");
    auto no_step = line;
    no_step.step = "";
    CHECK(show::log_line(no_step, Style{}) ==
          "[kimi-k3 worker:src/net 21:47:03] bash ctest -R sse");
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
