#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace json = boost::json;
using lol::tools::TodoStatus;

namespace {

json::object items(std::initializer_list<std::pair<const char*, const char*>> list) {
    json::array a;
    for (const auto& [text, status] : list) {
        a.push_back(json::object{{"text", text}, {"status", status}});
    }
    return json::object{{"items", std::move(a)}};
}

} // namespace

TEST_CASE("todo: an empty item text is refused and the list is kept", "[tools][todo]") {
    lol::test::ToolHarness h;
    h.agent.todo = {{.text = "keep", .status = TodoStatus::pending}};
    const auto r = h.call(lol::tools::todo_tool(), items({{"  ", "pending"}}));
    CHECK(r.is_error);
    REQUIRE(h.agent.todo.size() == 1);
    CHECK(h.agent.todo[0].text == "keep");
}

TEST_CASE("todo: a list without PRs is rendered flat, in order", "[tools][todo]") {
    lol::test::ToolHarness h;
    const auto r =
        h.call(lol::tools::todo_tool(),
               items({{"write test", "done"}, {"fix bug", "in_progress"}, {"open PR", "pending"}}));
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "[x] write test\n[~] fix bug\n[ ] open PR");
    REQUIRE(h.agent.todo.size() == 3);
    CHECK(h.agent.todo[1].status == TodoStatus::in_progress);
}

TEST_CASE("todo: two in_progress items get a note", "[tools][todo]") {
    lol::test::ToolHarness h;
    const auto r =
        h.call(lol::tools::todo_tool(), items({{"a", "in_progress"}, {"b", "in_progress"}}));
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.find("keep one at a time") != std::string::npos);
}

TEST_CASE("todo: an empty list clears what is settled, not what is open", "[tools][todo]") {
    lol::test::ToolHarness h;
    h.agent.todo = {{.text = "x", .status = TodoStatus::done}};
    auto r = h.call(lol::tools::todo_tool(), json::object{{"items", json::array{}}});
    CHECK(r.content == "todo list cleared");
    CHECK(h.agent.todo.empty());
    h.agent.todo = {{.text = "y", .status = TodoStatus::pending}};
    r = h.call(lol::tools::todo_tool(), json::object{{"items", json::array{}}});
    REQUIRE(h.agent.todo.size() == 1);
    CHECK(h.agent.todo[0].status == TodoStatus::dropped);
    CHECK(r.content.contains("note: left out, so dropped: y"));
}

TEST_CASE("todo: an unknown status is refused by the schema", "[tools][todo]") {
    lol::tools::Registry reg;
    REQUIRE(reg.add(lol::tools::todo_tool()));
    const auto r = lol::tools::repair(reg, "todo", json::value(items({{"a", "started"}})));
    REQUIRE_FALSE(r);
    CHECK(r.error().find("must be one of") != std::string::npos);
}

namespace {

lol::tools::ToolResult call_with(lol::test::ToolHarness& h, std::string_view list) {
    return h.call(lol::tools::todo_tool(),
                  json::parse(std::string{R"({"items":)"} + std::string{list} + "}").as_object());
}

} // namespace

TEST_CASE("todo: work for several PRs comes back by PR, a dropped item with its reason",
          "[tools][todo]") {
    lol::test::ToolHarness h;
    const auto r = call_with(h,
                             R"([{"text":"list orders","status":"done","pr":"orders API"},
                                 {"text":"revenue per month","status":"in_progress","pr":"chart page",
                                  "needs":["orders API"]},
                                 {"text":"export as CSV","status":"dropped","pr":"chart page",
                                  "why":"the API has it"},
                                 {"text":"one per order","status":"pending","pr":"invoices",
                                  "needs":["chart page"]}])");
    REQUIRE_FALSE(r.is_error);
    // A finished PR is one line: the list stays small over a long program.
    CHECK(r.content == "PR orders API: done (1 item)\n"
                       "PR chart page: 0/1 done\n"
                       "  [~] revenue per month\n"
                       "  [-] export as CSV (dropped: the API has it)\n"
                       "PR invoices: 0/1 done, needs chart page\n"
                       "  [ ] one per order");
    REQUIRE(h.agent.todo.size() == 4);
    CHECK(h.agent.todo[1].needs == std::vector<std::string>{"orders API"});
    CHECK(h.agent.todo[2].status == TodoStatus::dropped);
    CHECK(h.agent.todo[2].why == "the API has it");
}

TEST_CASE("todo: an item's need inside its own PR shows on the item", "[tools][todo]") {
    lol::test::ToolHarness h;
    const auto r = call_with(h,
                             R"([{"text":"schema","status":"pending","pr":"db"},
                                 {"text":"index","status":"pending","pr":"db","needs":["schema"]},
                                 {"text":"page","status":"pending","pr":"ui","needs":["db"]}])");
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "PR db: 0/2 done\n"
                       "  [ ] schema\n"
                       "  [ ] index (needs schema)\n"
                       "PR ui: 0/1 done, needs db\n"
                       "  [ ] page"); // what the PR waits for is on its line, once
}

TEST_CASE("todo: an open item the call left out is named, and stays as dropped", "[tools][todo]") {
    lol::test::ToolHarness h;
    REQUIRE_FALSE(
        call_with(h, R"([{"text":"a","status":"done"},{"text":"b","status":"pending"}])").is_error);
    const auto r = call_with(h, R"([{"text":"c","status":"in_progress"}])");
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.contains("[-] b (dropped: no reason given)"));
    CHECK(r.content.contains("note: left out, so dropped: b. Name it again to keep it"));
    CHECK(r.content.contains("[x] a")); // a done one stays done
}

TEST_CASE("todo: starting what still waits for something gets a note, never a refusal",
          "[tools][todo]") {
    lol::test::ToolHarness h;
    const auto r = call_with(h, R"([{"text":"schema","status":"pending","pr":"db"},
                                    {"text":"page","status":"in_progress","pr":"ui","needs":["db"]},
                                    {"text":"docs","status":"pending","needs":["the moon"]}])");
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.contains("note: page is in progress, but db is not done"));
    CHECK(r.content.contains("note: docs needs the moon, which is no PR or item on the list"));
    CHECK(h.agent.todo.size() == 3);
}
