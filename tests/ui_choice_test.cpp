#include "lol/ui/choice.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <vector>

using namespace lol::ui;

namespace {

Choice effort(std::size_t at) {
    return Choice{"Effort",
                  {"Faster", "Smarter"},
                  {{"auto", "lol picks: low for main"}, {"off", "none"}, {"high", "most\x1b[2J"}},
                  at};
}

} // namespace

TEST_CASE("ui choice: arrows move the mark, Enter takes it, Esc leaves it", "[ui]") {
    auto c = effort(1);
    CHECK(c.at() == 1);
    CHECK(c.key({KeyKind::right}) == FormState::open);
    CHECK(c.key({KeyKind::right}) == FormState::open); // no further than the last
    CHECK(c.at() == 2);
    CHECK(c.key({KeyKind::left}) == FormState::open);
    CHECK(c.key({KeyKind::left}) == FormState::open);
    CHECK(c.key({KeyKind::left}) == FormState::open);
    CHECK(c.at() == 0);
    CHECK(c.key({KeyKind::text, U'x'}) == FormState::open); // no word is typed here
    CHECK(c.at() == 0);
    CHECK(c.key({KeyKind::enter}) == FormState::done);
    CHECK(c.key({KeyKind::esc}) == FormState::cancelled);
    CHECK(effort(99).at() == 2);
}

TEST_CASE("ui choice: it gives way to what must not wait, and its title is one row", "[ui]") {
    test::VtSink sink{24, 80};
    Screen screen{sink, {.size = {.rows = 24, .cols = 80}, .style = Style{}}};
    REQUIRE(screen.open(1));
    test::ScriptedKeys keys{{{{KeyKind::right}}, {}, {{KeyKind::enter}}}};
    int asked = 0;
    auto c = effort(0);
    const auto got = run_choice(screen, keys, c, Style{}, [&asked] { return ++asked == 3; });
    REQUIRE_FALSE(got);
    CHECK(got.error().code == Code::cancelled);
    CHECK(keys.reads() == 2); // the Enter behind it is not its own
    auto taken = effort(0);
    CHECK(run_choice(screen, keys, taken, Style{}) == 0);

    const Choice named{"Effort · a\nb\x1b[31m", {}, {{"auto", ""}}, 0};
    CHECK(named.render(80, Style{}).front() == " Effort · a b");
}

TEST_CASE("ui choice: a slider points at the marked word, its meaning below", "[ui]") {
    using Rows = std::vector<std::string>;
    CHECK(effort(0).render(80, Style{}) == Rows{" Effort",
                                                "   Faster      Smarter",
                                                "   ─▲─────────────────",
                                                "   auto    off    high",
                                                "   lol picks: low for main",
                                                " ←/→ choose · Enter takes it · Esc leaves it"});
    CHECK(effort(2).render(80, Style{}).at(2) == "   ────────────────▲──");
    CHECK_FALSE(effort(2).render(80, Style{}).at(4).contains('\x1b'));
    CHECK(effort(2).render(20, Style{}).at(1) == "   ◂ high ▸"); // no columns for all of them
    for (std::size_t width = 0; width <= 80; ++width) {
        for (std::size_t at = 0; at < 3; ++at) {
            for (const auto& row : effort(at).render(width, Style{.color = true})) {
                INFO(width);
                CHECK(text::width(row) <= width);
            }
        }
    }
}
