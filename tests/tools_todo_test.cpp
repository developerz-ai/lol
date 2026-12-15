#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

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

TEST_CASE("todo: the list is replaced whole and rendered", "[tools][todo]") {
    lol::test::ToolHarness h;
    h.agent.todo = {{.text = "old", .status = TodoStatus::done}};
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

TEST_CASE("todo: an empty list clears it", "[tools][todo]") {
    lol::test::ToolHarness h;
    h.agent.todo = {{.text = "x", .status = TodoStatus::pending}};
    const auto r = h.call(lol::tools::todo_tool(), json::object{{"items", json::array{}}});
    CHECK(r.content == "todo list cleared");
    CHECK(h.agent.todo.empty());
}

TEST_CASE("todo: an unknown status is refused by the schema", "[tools][todo]") {
    lol::tools::Registry reg;
    REQUIRE(reg.add(lol::tools::todo_tool()));
    const auto r = lol::tools::repair(reg, "todo", json::value(items({{"a", "started"}})));
    REQUIRE_FALSE(r);
    CHECK(r.error().find("must be one of") != std::string::npos);
}
