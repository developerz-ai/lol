#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

namespace json = boost::json;

TEST_CASE("done_when: an empty list is refused by the schema", "[tools][done_when]") {
    lol::tools::Registry reg;
    REQUIRE(reg.add(lol::tools::done_when_tool()));
    const auto r =
        lol::tools::repair(reg, "done_when", json::value(json::object{{"items", json::array{}}}));
    REQUIRE_FALSE(r);
    CHECK(r.error().find("at least 1") != std::string::npos);
}

TEST_CASE("done_when: a blank item is refused and nothing is recorded", "[tools][done_when]") {
    lol::test::ToolHarness h;
    h.agent.done_when = {"before"};
    const auto r =
        h.call(lol::tools::done_when_tool(), json::object{{"items", json::array{"ok", " "}}});
    CHECK(r.is_error);
    CHECK(h.agent.done_when == std::vector<std::string>{"before"});
}

TEST_CASE("done_when: records the items, a second call refines (replaces)", "[tools][done_when]") {
    lol::test::ToolHarness h;
    auto r = h.call(lol::tools::done_when_tool(),
                    json::object{{"items", json::array{"ctest passes", "PR merged"}}});
    CHECK(r.content == "recorded 2 items");
    r = h.call(lol::tools::done_when_tool(),
               json::object{{"items", json::array{"bin/check green"}}});
    CHECK(r.content == "recorded 1 items");
    CHECK(h.agent.done_when == std::vector<std::string>{"bin/check green"});
}
