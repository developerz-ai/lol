#include "lol/ui/checklist.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace lol::ui;
using enum CheckState;

namespace {

std::vector<CheckGroup> plan() {
    return {{.title = "orders API",
             .landed = "#12 merged",
             .items = {{.text = "list orders with paging", .state = done},
                       {.text = "sort by date", .state = done}}},
            {.title = "chart page",
             .items = {{.text = "revenue per month", .state = active},
                       {.text = "filter by region"},
                       {.text = "export as CSV", .state = dropped, .why = "the API has it already"},
                       {.text = "a legend", .state = dropped}}},
            {.title = "invoices",
             .waits = {"chart page"},
             .items = {{.text = "one per order"}, {.text = "as PDF"}}}};
}

} // namespace

TEST_CASE("ui checklist: no list, no line", "[ui]") {
    CHECK(checklist({}, false, 80, Style{}).empty());
    CHECK(checklist({}, true, 80, Style{}).empty());
}

TEST_CASE("ui checklist: short, whole, flat and narrow", "[ui]") {
    auto groups = plan();
    auto out = test::joined(checklist(groups, false, 80, Style{}));
    out +=
        "--- whole, in colour\n" + test::joined(checklist(groups, true, 80, Style{.color = true}));
    for (int i = 0; i < 6; ++i) {
        groups[2].items.push_back({.text = "more " + std::to_string(i)});
    }
    out += "--- long\n" + test::joined(checklist(groups, false, 80, Style{}));
    const std::vector<CheckGroup> flat{
        {.items = {{.text = "reproduce it", .state = done},
                   {.text = "fix the cause", .waits = {"a\x1b[2Jb", "c"}}}}};
    out += "--- flat\n" + test::joined(checklist(flat, false, 80, Style{}));
    out += "--- narrow\n" + test::joined(checklist(plan(), false, 24, Style{}));
    test::check_golden("checklist", out);
    for (const auto& line : checklist(plan(), true, 24, Style{})) {
        CHECK(text::width(line) <= 24);
    }
}

TEST_CASE("ui checklist: what a model wrote cannot drive the terminal", "[ui]") {
    const auto out = test::joined(
        checklist({{.title = "a\x1b]52;c;U0VD\x07"
                             "b\nc",
                    .items = {{.text = "x\x1b[2J\ny", .state = dropped, .why = "\r"}}}},
                  true,
                  80,
                  Style{}));
    CHECK(out.contains("ab c"));
    CHECK(out.contains("x y"));
    CHECK_FALSE(out.contains('\x1b'));
    CHECK_FALSE(out.contains('\r'));
}
