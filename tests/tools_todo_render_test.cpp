// The todo list stays small over a long program (plan 2026/12/18/101 § 10 step 4): a finished PR
// is one line, in the tool's output and in every compaction's pins.
#include "lol/tools/todo_list.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <vector>

using lol::tools::render_todo;
using lol::tools::TodoItem;
using lol::tools::TodoStatus;

TEST_CASE("todo: a finished PR collapses to one line, an open one keeps its items",
          "[tools][todo]") {
    const std::vector<TodoItem> items{
        {.text = "schema", .status = TodoStatus::done, .pr = "db"},
        {.text = "index", .status = TodoStatus::done, .pr = "db"},
        {.text = "csv", .status = TodoStatus::dropped, .pr = "db", .why = "later"},
        {.text = "page", .pr = "ui", .needs = {"db"}},
        {.text = "notes", .status = TodoStatus::done}};
    CHECK(render_todo(items) == "PR db: done (3 items, 1 dropped)\n"
                                "PR ui: 0/1 done\n"
                                "  [ ] page\n"
                                "No PR: 1/1 done\n"
                                "  [x] notes\n");
}

TEST_CASE("todo: a PR with nothing done is not finished, and stays whole", "[tools][todo]") {
    const std::vector<TodoItem> items{
        {.text = "a", .status = TodoStatus::dropped, .pr = "x", .why = "moot"},
        {.text = "b", .status = TodoStatus::done, .pr = "y"}};
    CHECK(render_todo(items) == "PR x: 0/0 done\n"
                                "  [-] a (dropped: moot)\n"
                                "PR y: done (1 item)\n");
}

TEST_CASE("todo: a hundred finished PRs take a hundred lines", "[tools][todo]") {
    std::vector<TodoItem> items;
    for (int pr = 0; pr < 100; ++pr) {
        for (int i = 0; i < 10; ++i) {
            items.push_back({.text = std::format("item {} of {}", i, pr),
                             .status = TodoStatus::done,
                             .pr = std::format("pr{}", pr)});
        }
    }
    const auto text = render_todo(items);
    CHECK(std::ranges::count(text, '\n') == 100);
}
