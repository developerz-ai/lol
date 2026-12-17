#include "lol/tools/todo_list.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

using namespace lol::tools;
using enum TodoStatus;
using Items = std::vector<TodoItem>;
using Texts = std::vector<std::string>;

namespace {

TodoItem item(std::string text, TodoStatus status = pending, std::string pr = {}) {
    return {.text = std::move(text), .status = status, .pr = std::move(pr)};
}

TodoItem lost(std::string text, std::string pr = {}) {
    return {.text = std::move(text), .status = dropped, .pr = std::move(pr), .left_out = true};
}

} // namespace

TEST_CASE("todo list: an open item a call leaves out is named and stays as dropped", "[tools]") {
    const Items old{item("a", done), item("b", in_progress), item("c")};
    const auto got = update_todo(old, {item("a", done), item("c", in_progress)});
    CHECK(got.left_out == Texts{"b"});
    CHECK(got.items == Items{item("a", done), lost("b"), item("c", in_progress)});
    // Named once; and back as it was when the model sends it again.
    const auto again = update_todo(got.items, {item("a", done), item("c", done)});
    CHECK(again.left_out.empty());
    CHECK(again.items == Items{item("a", done), lost("b"), item("c", done)});
    const auto back = update_todo(again.items, {item("a", done), item("b"), item("c", done)});
    CHECK(back.items == Items{item("a", done), item("b"), item("c", done)});
}

TEST_CASE("todo list: a done item a call leaves out stays done, in its place", "[tools]") {
    const Items old{item("a", done), item("b", done), item("c", in_progress), item("d")};
    const auto got = update_todo(old, {item("c", done), item("d", in_progress)});
    CHECK(got.items ==
          Items{item("a", done), item("b", done), item("c", done), item("d", in_progress)});
}

TEST_CASE("todo list: an item dropped for a reason stays, named again or not", "[tools]") {
    auto csv = item("export as CSV", dropped);
    csv.why = "the API has it already";
    const auto got =
        update_todo({item("export as CSV"), item("filters")}, {item("filters", in_progress), csv});
    CHECK(got.left_out.empty());
    CHECK(got.items == Items{item("filters", in_progress), csv});
    const auto later = update_todo(got.items, {item("filters", done)});
    CHECK(later.left_out.empty());
    CHECK(later.items == Items{item("filters", done), csv});
}

TEST_CASE("todo list: new words in the same place of a PR are the same item", "[tools]") {
    const Items old{
        item("list", done, "API"), item("write it", pending, "API"), item("x", pending, "UI")};
    const auto got = update_todo(old,
                                 {item("list", done, "API"),
                                  item("page the list, with tests", in_progress, "API"),
                                  item("x", pending, "UI")});
    CHECK(got.left_out.empty());
    CHECK(got.items.size() == 3);
}

TEST_CASE("todo list: the same text in two PRs is two items", "[tools]") {
    const Items old{item("tests", done, "A"), item("tests", pending, "B")};
    const auto got = update_todo(old, {item("tests", in_progress, "B")});
    CHECK(got.left_out.empty());
    CHECK(got.items == Items{item("tests", done, "A"), item("tests", in_progress, "B")});
    // A new PR's item is never the same words of another PR still on the list.
    const auto next = update_todo({item("tests", done, "A"), item("x", pending, "A")},
                                  {item("x", pending, "A"), item("tests", pending, "B")});
    CHECK(next.items ==
          Items{item("tests", done, "A"), item("x", pending, "A"), item("tests", pending, "B")});
    // Only a PR the call no longer names lets an item move to another by its words.
    const auto moved = update_todo({item("tests", in_progress, "A")}, {item("tests", done, "A2")});
    CHECK(moved.left_out.empty());
    CHECK(moved.items == Items{item("tests", done, "A2")});
}

TEST_CASE("todo list: a need left out of the list still holds what needs it", "[tools]") {
    auto page = item("page", in_progress);
    page.needs = {"schema"};
    const auto got = update_todo({item("schema"), item("page")}, {page});
    CHECK(got.left_out == Texts{"schema"});
    CHECK(waits_for(got.items, got.items[1]) == Texts{"schema"}); // dropped by no one's choice
    auto csv = item("schema", dropped);
    csv.why = "not needed";
    CHECK(waits_for({csv, page}, page).empty()); // dropped for a reason: settled
}

TEST_CASE("todo list: an empty call clears what is settled, not what is open", "[tools]") {
    CHECK(update_todo({item("a", done), item("b", dropped)}, {}).items.empty());
    const auto got = update_todo({item("a", done), item("b")}, {});
    CHECK(got.left_out == Texts{"b"});
    CHECK(got.items == Items{lost("b")});
    CHECK(update_todo({}, {}).items.empty());
}

TEST_CASE("todo list: grouped by PR in the order they appear", "[tools]") {
    const auto groups = by_pr({item("1", done, "API"),
                               item("2", pending, "UI"),
                               item("3", dropped, "API"),
                               item("4", dropped, "old")});
    REQUIRE(groups.size() == 3);
    CHECK(groups[0].pr == "API");
    CHECK(groups[0].items.size() == 2);
    CHECK(groups[0].finished());
    CHECK_FALSE(groups[1].finished());
    CHECK_FALSE(groups[2].finished()); // nothing of it was done
    CHECK(by_pr({item("x")}).at(0).pr.empty());
}

TEST_CASE("todo list: what an item or a PR still waits for", "[tools]") {
    Items list{item("schema", done, "db"),
               item("index", pending, "db"),
               item("page", pending, "ui"),
               item("docs")};
    list[2].needs = {"db", "schema"};
    list[3].needs = {"page"};
    CHECK(waits_for(list, list[2]) == Texts{"db"}); // the item is done, its PR is not
    CHECK(waits_for(list, list[3]) == Texts{"page"});
    CHECK(waits_for_pr(list, "ui") == Texts{"db"});
    list[1].status = dropped; // a dropped item no longer holds its PR
    CHECK(waits_for(list, list[2]).empty());
    CHECK(waits_for_pr(list, "ui").empty());
    CHECK(unknown_needs(list).empty());
    list[1].needs = {"db"}; // its own PR is the PR it is part of, nothing it waits for
    list[1].status = pending;
    CHECK(waits_for(list, list[1]).empty());
    list[1].status = dropped;
    list[3].needs.emplace_back("the moon");
    CHECK(unknown_needs(list) ==
          std::vector<std::pair<std::string, std::string>>{{"docs", "the moon"}});
}

TEST_CASE("todo list: an update keeps what an item needs", "[tools]") {
    auto old = item("page", pending, "ui");
    old.needs = {"db"};
    auto next = item("page", in_progress, "ui");
    next.needs = {"db"};
    const auto u = update_todo({old}, {next});
    REQUIRE(u.items.size() == 1);
    CHECK(u.items[0].needs == Texts{"db"});
}

TEST_CASE("todo list: a done item is never taken for one reworded in its place", "[tools]") {
    const auto got = update_todo({item("a", done), item("b")}, {item("c", in_progress)});
    REQUIRE(got.items.size() == 3);
    CHECK(got.items[0].text == "a"); // still done, where it was: c is new
    CHECK(got.items[0].status == done);
    CHECK(got.left_out == Texts{"b"});
}
