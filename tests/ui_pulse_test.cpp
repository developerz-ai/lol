#include "lol/ui/pulse.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

PulseSnapshot sample() {
    PulseSnapshot s;
    s.goal = "lol v1";
    s.done_when = {{"net merged", true}, {"provider green", false}};
    s.todo = {{"net", "done"}, {"provider", "in_progress"}};
    s.prs = {{.number = 12, .state = "merged"}, {.number = 13, .state = "open"}};
    s.agents = {{"worker:provider", "openai-chat tool-call assembly"}};
    s.recent = {"✓ bash ctest -R provider (4.1 s)"};
    s.elapsed = 32min;
    s.finished = {{"net client", 12min}, {"config", 8min}};
    return s;
}

constexpr std::string_view kReply =
    "done    net client + SSE parser merged (#12) · config refs green\n"
    "now     provider: openai-chat tool-call assembly (worker kimi)\n"
    "next    agent loop, then UI\n"
    "ETA     ~45 min (±15) · PRs 1 merged / 3 planned\n";

} // namespace

TEST_CASE("ui pulse: a reply missing a line is an error", "[ui]") {
    const auto r = parse_pulse("done a\nnow b\nnext c\n");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::invalid);
    CHECK_FALSE(parse_pulse("").has_value());
}

TEST_CASE("ui pulse: parses the four lines in any order and case, fences ignored", "[ui]") {
    const auto p = parse_pulse(kReply);
    REQUIRE(p.has_value());
    CHECK(p->done == "net client + SSE parser merged (#12) · config refs green");
    CHECK(p->now == "provider: openai-chat tool-call assembly (worker kimi)");
    CHECK(p->next == "agent loop, then UI");
    CHECK(p->eta == 45min);
    CHECK(p->range == 15min);

    const auto q =
        parse_pulse("```\nETA: ~1h 10 min (± 20)\nNEXT: x\nNow: y\nDone: z \x1b[2J\n```\n");
    REQUIRE(q.has_value());
    CHECK(q->eta == 70min);
    CHECK(q->range == 20min);
    CHECK(q->done == "z");

    const auto r = parse_pulse("done a\nnow b\nnext c\nETA unknown\n");
    REQUIRE(r.has_value());
    CHECK_FALSE(r->eta.has_value());
}

TEST_CASE("ui pulse: a model that knows no ETA says `?`", "[ui]") {
    const auto p =
        parse_pulse("done nothing\nnow tests\nnext docs\nETA ? · PRs 0 merged / 1 opened\n");
    REQUIRE(p);
    CHECK_FALSE(p->eta);
    CHECK(p->next == "docs");
}

TEST_CASE("ui pulse: the model's ETA is clamped to half..double the pace ETA", "[ui]") {
    auto p = *parse_pulse(kReply);
    // Nothing finished yet: a number would be a guess, and so would its range.
    CHECK_FALSE(clamp_eta(p, std::nullopt).eta);
    CHECK_FALSE(clamp_eta(p, std::nullopt).range);
    CHECK(clamp_eta(p, 60min).eta == 45min);
    CHECK(clamp_eta(p, 10min).eta == 20min);
    CHECK(clamp_eta(p, 200min).eta == 100min);
}

TEST_CASE("ui pulse: prompt variables are one line each, from state", "[ui]") {
    const auto vars = pulse_vars(sample());
    const auto get = [&](std::string_view k) {
        for (const auto& [key, value] : vars) {
            if (key == k) {
                return value;
            }
        }
        FAIL("missing variable " << k);
        return std::string{};
    };
    CHECK(vars.size() == 8);
    CHECK(get("done_when") == "met: net merged · open: provider green");
    CHECK(get("prs") == "#12 merged · #13 open");
    CHECK(get("todo") == "done: net · in_progress: provider");
    CHECK(get("pace") == "net client 12 min, config 8 min");
    CHECK(get("elapsed") == "32 min");
    PulseSnapshot empty;
    empty.goal = "two\nlines";
    const auto none = pulse_vars(empty);
    CHECK(none[0].second == "two lines");
    CHECK(none[3].second == "unknown"); // not `none`: the model would say so in the note
    CHECK(none[7].second == "unknown");
}

TEST_CASE("ui pulse: every 10 minutes, never in the first 10, never twice with nothing new",
          "[ui]") {
    PulseSchedule schedule;
    const auto a = fingerprint(sample());
    CHECK_FALSE(schedule.due(9min, a));
    CHECK(schedule.due(10min, a));
    CHECK_FALSE(schedule.due(11min, a));
    CHECK_FALSE(schedule.due(20min, a)); // nothing new: skipped, and the mark is used up
    auto s = sample();
    s.prs[1].state = "merged";
    const auto b = fingerprint(s);
    CHECK(a != b);
    CHECK_FALSE(schedule.due(25min, b));
    CHECK(schedule.due(30min, b));
    CHECK(schedule.due(55min, fingerprint(PulseSnapshot{}))); // a late tick still pulses once
    CHECK_FALSE(schedule.due(59min, a));
}

TEST_CASE("ui pulse: rendered block", "[ui]") {
    const auto p = *parse_pulse(kReply);
    const PulseTotals totals{.tokens = 214'000, .tokens_subs = 52'000, .cost_usd = 0.84};
    std::string out = test::joined(render_pulse(p, sample(), totals, "21:40", 100, Style{}));
    out += test::joined(render_pulse(p, sample(), totals, "21:40", 60, Style{.color = true}));
    test::check_golden("pulse", out);
    PulseSnapshot asked = sample(); // GitHub may only have queued it, so it is not merged yet
    asked.prs.push_back({.number = 14, .state = "asked to merge"});
    asked.prs.push_back({.number = 15, .state = "closed"});
    CHECK(test::joined(render_pulse(p, asked, totals, "21:40", 100, Style{}))
              .contains("PRs 1 merged / 3 opened · 2 open"));

    auto silent = p;
    silent.done.clear();
    CHECK_FALSE(test::joined(render_pulse(silent, sample(), totals, "21:40", 100, Style{}))
                    .contains("done"));

    PulseSnapshot none; // no PR opened: no count of them
    CHECK_FALSE(test::joined(render_pulse(p, none, totals, "21:40", 100, Style{})).contains("PR"));
    auto days = sample();
    days.elapsed = std::chrono::minutes{148};
    CHECK(test::joined(render_pulse(p, days, totals, "21:40", 100, Style{})).contains("2h28m in"));
}

TEST_CASE("ui pulse: ETA numbers of any length, never an overflow", "[ui]") {
    const auto eta = [](std::string_view line) {
        const auto p = parse_pulse("done a\nnow b\nnext c\n" + std::string{line} + "\n");
        REQUIRE(p.has_value());
        return p.value_or(Pulse{}).eta;
    };
    CHECK(eta("ETA ~120 min (±30)") == std::chrono::minutes{120});
    CHECK(eta("ETA ~ 2h 5 min") == std::chrono::minutes{125});
    CHECK_FALSE(eta("ETA ~1h 2147483647 min").has_value());
    CHECK_FALSE(eta("ETA ~99999999999 min").has_value());
    CHECK_FALSE(eta("ETA about 3 h, ~ soon").has_value());
}
