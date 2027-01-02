#include "lol/ui/picks.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

PicksForm two() {
    return PicksForm{{{.question = "Pay for a coding plan to run workers on GLM?",
                       .options = {"no, use the router", "yes"},
                       .why = "workers cost a third"},
                      {.question = "Pricing page style",
                       .options = {"match the docs site", "bold landing", "plain"}}}};
}

} // namespace

TEST_CASE("ui picks: keys that change nothing say so and touch nothing", "[ui]") {
    auto form = two();
    CHECK_FALSE(form.key(PicksKey::left)); // already on the first
    CHECK_FALSE(form.key(PicksKey::up));
    CHECK_FALSE(form.picks()[0].touched);
    CHECK_FALSE(form.accepted());
}

TEST_CASE("ui picks: options by index fit all of them, or change nothing", "[ui]") {
    auto form = two();
    form.answer("my own");
    using Options = std::vector<std::size_t>;
    for (const auto& wrong : {Options{}, Options{1}, Options{1, 1, 1}, Options{1, 3}}) {
        CHECK_FALSE(form.choose(wrong));
    }
    CHECK_FALSE(form.accepted());
    CHECK(form.picks()[0].answer() == "my own");
    CHECK(form.choose(Options{1, 2}));
    CHECK(form.accepted());
    CHECK(form.picks()[0].answer() == "yes");
    CHECK(form.picks()[1].answer() == "plain");
    CHECK(form.picks()[1].touched);
}

TEST_CASE("ui picks: arrows choose, Enter accepts everything", "[ui]") {
    auto form = two();
    CHECK(form.key(PicksKey::down));
    CHECK_FALSE(form.key(PicksKey::down));
    CHECK(form.key(PicksKey::right));
    CHECK(form.key(PicksKey::right));
    CHECK_FALSE(form.key(PicksKey::right));
    CHECK(form.picks()[1].answer() == "plain");
    CHECK_FALSE(form.picks()[0].touched);
    CHECK(form.key(PicksKey::enter));
    CHECK(form.accepted());
    CHECK(form.picks()[0].answer() == "no, use the router");
    CHECK(form.picks()[0].touched); // seen, and accepted
}

TEST_CASE("ui picks: the user's own words stand until an arrow takes an option again", "[ui]") {
    auto form = two();
    form.answer("only for this month");
    CHECK(form.picks()[0].answer() == "only for this month");
    CHECK_FALSE(form.accepted());
    CHECK(form.key(PicksKey::up)); // the next pick was marked
    CHECK(form.key(PicksKey::right));
    CHECK(form.picks()[0].answer() == "no, use the router");
    PicksForm one{{{.question = "Name?", .options = {"shop", "store"}}}};
    one.answer("bazaar");
    CHECK(one.accepted()); // nothing is left to choose
}

TEST_CASE("ui picks: the screen", "[ui]") {
    auto form = two();
    std::string out = test::joined(form.render(100, 30, 60s, Style{}));
    form.answer("only for this month");
    out += test::joined(form.render(100, 30, 42s, Style{.color = true}));
    out += test::joined(form.render(44, 30, 42s, Style{}));
    test::check_golden("picks", out);
    for (const std::size_t width : {20UZ, 44UZ, 100UZ}) {
        for (const auto& row : form.render(width, 30, 1s, Style{})) {
            INFO(row);
            CHECK(text::width(row) <= width);
        }
    }
}

TEST_CASE("ui picks: a message's questions wait, and promise no answer of their own", "[ui]") {
    auto form = two();
    form.answer("only for this month");
    const auto rows = form.render(100, 30, std::nullopt, Style{});
    CHECK(rows.front() == " ? 2 picks, when you are ready");
    CHECK(rows.back().ends_with("Esc stops")); // a message is over then; a run pauses
    CHECK_FALSE(test::joined(rows).contains(" in "));
    PicksForm one{{{.question = "Name?", .options = {"shop", "store"}}}};
    CHECK(one.render(100, 30, std::nullopt, Style{}).front() == " ? 1 pick, when you are ready");
}

TEST_CASE("ui picks: what a model wrote cannot drive the terminal", "[ui]") {
    const PicksForm form{{{.question = "a\x1b]52;c;U0VD\x07q\nline",
                           .options = {"x\x1b[2J", "y\r"},
                           .why = "w\x1b[1A"}}};
    const auto out = test::joined(form.render(80, 30, 60s, Style{}));
    CHECK(out.contains("aq line"));
    CHECK_FALSE(out.contains("[2J"));
    CHECK_FALSE(out.contains("U0VD"));
    CHECK_FALSE(out.contains('\r'));
}

TEST_CASE("ui picks: a question wider than its column is shown whole, never cut", "[ui]") {
    const std::string question =
        "Should the nightly export also write the archive to the second bucket?";
    PicksForm form{{{.question = question, .options = {"yes", "no"}}}};
    const auto out = test::joined(form.render(80, 30, 60s, Style{}));
    INFO(out);
    CHECK(out.contains("second bucket?"));
}

TEST_CASE("ui picks: in a low window the marked one is whole, and the rest is counted", "[ui]") {
    using V = std::vector<std::string>;
    std::vector<Pick> picks;
    for (int i = 1; i <= 7; ++i) {
        picks.push_back({.question = std::format("Question {} of seven: which of these two?", i),
                         .options = {std::format("first {}", i), "the other one"},
                         .why = std::format("because {}", i)});
    }
    PicksForm form{std::move(picks)};
    // 80 by 14: each of them takes two rows at 60 columns.
    CHECK(form.render(60, 8, 60s, Style{}) ==
          V{" ? Before I start: 7 picks (defaults in 60 s)",
            " ▸ Question 1 of seven: which of these two?",
            "     ▸ first 1  1/2",
            "   Question 2 of seven: which of these two?",
            "     ▸ first 2  1/2",
            "   ↓ 5 more",
            "   why: because 1",
            " ←/→ choose · ↑/↓ next pick · Enter accepts all · or type y…"});
    form.answer("mine");
    form.answer("mine too"); // what is typed next is for the third, which shows by now
    CHECK(form.render(60, 8, 42s, Style{}) ==
          V{" ? Before I start: 7 picks (accepting in 42 s)",
            "   ↑ 2 more",
            " ▸ Question 3 of seven: which of these two?",
            "     ▸ first 3  1/2",
            "   ↓ 4 more",
            "   why: because 3",
            " ←/→ choose · ↑/↓ next pick · Enter accepts all · or type y…"});
    for (int i = 0; i < 6; ++i) {
        (void)form.key(PicksKey::down);
    }
    // What gives way first: the others, why, the keys, how many there are, and how long it waits.
    CHECK(form.render(60, 5, 9s, Style{}) ==
          V{" ? Before I start: 7 picks (accepting in 9 s)",
            "   ↑ 6 more",
            " ▸ Question 7 of seven: which of these two?",
            "     ▸ first 7  1/2",
            " ←/→ choose · ↑/↓ next pick · Enter accepts all · or type y…"});
    CHECK(form.render(60, 2, 9s, Style{}) ==
          V{" ▸ Question 7 of seven: which of these two?", "     ▸ first 7  1/2"});
    CHECK(form.render(60, 1, 9s, Style{}) == V{" ▸ Question 7 of seven: which of these two?"});
    CHECK(form.render(60, 0, 9s, Style{}).empty());
    CHECK(form.render(25, 3, 9s, Style{}) ==
          V{" ▸ Question 7 of seven:", "   which of these two?", "     ▸ first 7  1/2"});
    CHECK(form.render(20, 3, 9s, Style{}) ==
          V{" ▸ Question 7 of", "   seven: which of…", "     ▸ first 7  1/2"});
    for (const std::size_t rows : {1UZ, 2UZ, 3UZ, 4UZ, 7UZ, 12UZ, 40UZ}) {
        for (const std::size_t width : {20UZ, 44UZ, 100UZ}) {
            CHECK(form.render(width, rows, 9s, Style{}).size() <= rows);
        }
    }
}
