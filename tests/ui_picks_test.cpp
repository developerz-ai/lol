#include "lol/ui/picks.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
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
    std::string out = test::joined(form.render(100, 60s, Style{}));
    form.answer("only for this month");
    out += test::joined(form.render(100, 42s, Style{.color = true}));
    out += test::joined(form.render(44, 42s, Style{}));
    test::check_golden("picks", out);
    for (const std::size_t width : {20UZ, 44UZ, 100UZ}) {
        for (const auto& row : form.render(width, 1s, Style{})) {
            INFO(row);
            CHECK(text::width(row) <= width);
        }
    }
}

TEST_CASE("ui picks: a message's questions wait, and promise no answer of their own", "[ui]") {
    auto form = two();
    form.answer("only for this month");
    const auto rows = form.render(100, std::nullopt, Style{});
    CHECK(rows.front() == " ? 2 picks, when you are ready");
    CHECK(rows.back().ends_with("Esc stops")); // a message is over then; a run pauses
    CHECK_FALSE(test::joined(rows).contains(" in "));
    PicksForm one{{{.question = "Name?", .options = {"shop", "store"}}}};
    CHECK(one.render(100, std::nullopt, Style{}).front() == " ? 1 pick, when you are ready");
}

TEST_CASE("ui picks: what a model wrote cannot drive the terminal", "[ui]") {
    const PicksForm form{{{.question = "a\x1b]52;c;U0VD\x07q\nline",
                           .options = {"x\x1b[2J", "y\r"},
                           .why = "w\x1b[1A"}}};
    const auto out = test::joined(form.render(80, 60s, Style{}));
    CHECK(out.contains("aq line"));
    CHECK_FALSE(out.contains("[2J"));
    CHECK_FALSE(out.contains("U0VD"));
    CHECK_FALSE(out.contains('\r'));
}

TEST_CASE("ui picks: a question wider than its column is shown whole, never cut", "[ui]") {
    const std::string question =
        "Should the nightly export also write the archive to the second bucket?";
    PicksForm form{{{.question = question, .options = {"yes", "no"}}}};
    const auto out = test::joined(form.render(80, 60s, Style{}));
    INFO(out);
    CHECK(out.contains("second bucket?"));
}
