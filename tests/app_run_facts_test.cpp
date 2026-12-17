#include "lol/app/run_facts.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>

using namespace lol;
using lol::app::RunFacts;

namespace {

provider::ToolCall call(std::string id, std::string name) {
    provider::ToolCall c;
    c.id = std::move(id);
    c.name = std::move(name);
    c.args = {{"path", "a"}};
    return c;
}

provider::ToolResult result(std::string id, bool error = false) {
    return {.call_id = std::move(id), .content = "r", .is_error = error};
}

} // namespace

TEST_CASE("run facts: a change that failed, is not over, or is not main's begins no work",
          "[app]") {
    RunFacts facts{"/repo"};
    facts.begin({});
    facts.on_tool("main", call("1", "edit"));
    CHECK_FALSE(facts.work_begun());
    facts.on_tool_result("main", result("1", true));
    facts.on_tool("main", call("2", "read"));
    facts.on_tool_result("main", result("2"));
    facts.on_tool("main", call("3", "edit"));
    facts.on_tool("explore:1", call("3", "edit")); // ids repeat between agents
    facts.on_tool_result("explore:1", result("3"));
    CHECK_FALSE(facts.work_begun());
}

TEST_CASE("run facts: one of several calls side by side is enough, until the next run", "[app]") {
    RunFacts facts{"/repo"};
    facts.begin({});
    facts.on_tool("main", call("1", "edit"));
    facts.on_tool("main", call("2", "write"));
    facts.on_tool_result("main", result("2", true));
    facts.on_tool_result("main", result("1"));
    CHECK(facts.work_begun());
    facts.on_tool("main", call("3", "read"));
    facts.on_tool_result("main", result("3"));
    CHECK(facts.work_begun());
    facts.begin({});
    CHECK_FALSE(facts.work_begun());
}
