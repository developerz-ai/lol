#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/tool.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace lol::tools;
namespace json = boost::json;

namespace {

// Echoes its args back so a test sees what repair produced.
Tool echo(std::string name, std::string_view schema_text) {
    return Tool{.name = std::move(name),
                .description = "echo",
                .schema = schema(schema_text),
                .run = [](const Args& a, Ctx&) -> boost::asio::awaitable<ToolResult> {
                    co_return ok(json::serialize(a));
                }};
}

Registry registry() {
    Registry r;
    REQUIRE(r.add(echo("bash", R"({"type":"object","properties":{"command":{"type":"string"},
        "silence_ms":{"type":"integer"},"background":{"type":"boolean"}},"required":["command"]})")));
    REQUIRE(r.add(echo("read", R"({"type":"object","properties":{"path":{"type":"string"},
        "offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["path"]})")));
    REQUIRE(r.add(echo("edit", R"({"type":"object","properties":{"path":{"type":"string"},
        "edits":{"type":"array","items":{"type":"object","properties":{"old":{"type":"string"},
        "new":{"type":"string"},"all":{"type":"boolean"}},"required":["old","new"]}}},
        "required":["path","edits"]})")));
    REQUIRE(r.add(echo("web_search", R"({"type":"object","properties":{"queries":{"type":"array",
        "items":{"type":"string"},"minItems":1,"maxItems":10}},"required":["queries"]})")));
    REQUIRE(r.add(echo("todo", R"({"type":"object","properties":{"items":{"type":"array","items":{
        "type":"object","properties":{"text":{"type":"string"},"status":{"type":"string",
        "enum":["pending","in_progress","done"]}},"required":["text","status"]}}},"required":["items"]})")));
    return r;
}

json::object args_of(const Registry& r, std::string_view name, std::string_view raw) {
    auto rep = repair(r, name, json::parse(raw));
    REQUIRE(rep);
    return rep->args;
}

} // namespace

TEST_CASE("an unknown tool lists the available ones", "[tools][repair]") {
    const auto r = registry();
    auto rep = repair(r, "launch_rocket", json::object{});
    REQUIRE_FALSE(rep);
    CHECK(rep.error() ==
          "unknown tool launch_rocket; available: bash, read, edit, web_search, todo");
}

TEST_CASE("unrepairable args return the error with the schema", "[tools][repair]") {
    const auto r = registry();
    auto rep = repair(r, "read", json::parse(R"({"path": 12})"));
    REQUIRE_FALSE(rep);
    CHECK(rep.error().starts_with("read: path must be string; schema: {"));
    CHECK_FALSE(repair(r, "read", json::parse(R"({})")));
    CHECK_FALSE(repair(r, "read", json::value("{not json")));
    CHECK_FALSE(repair(r, "read", json::parse("[1,2]")));
    auto unknown = repair(r, "read", json::parse(R"({"path":"a","timeout":5})"));
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error().find("unknown field timeout; fields: path, offset, limit") !=
          std::string::npos);
    auto bad_enum = repair(r, "todo", json::parse(R"({"items":[{"text":"x","status":"later"}]})"));
    REQUIRE_FALSE(bad_enum);
    CHECK(bad_enum.error().find("items[0].status must be one of") != std::string::npos);
    CHECK_FALSE(repair(r, "web_search", json::parse(R"({"queries":[]})")));
}

TEST_CASE("tool names repair by alias, case and separators", "[tools][repair]") {
    const auto r = registry();
    for (const auto* n : {"Bash", "shell", "run_shell_command", "BASH"}) {
        auto rep = repair(r, n, json::parse(R"({"command":"ls"})"));
        REQUIRE(rep);
        CHECK(rep->tool->name == "bash");
    }
    for (const auto* n : {"Read", "read_file", "view", "ReadFile", "read-file"}) {
        auto rep = repair(r, n, json::parse(R"({"path":"a"})"));
        REQUIRE(rep);
        CHECK(rep->tool->name == "read");
    }
    for (const auto* n : {"WebSearch", "web-search", "Web_Search"}) {
        auto rep = repair(r, n, json::parse(R"({"queries":["x"]})"));
        REQUIRE(rep);
        CHECK(rep->tool->name == "web_search");
    }
}

TEST_CASE("args are coerced to the schema", "[tools][repair]") {
    const auto r = registry();
    CHECK(json::serialize(args_of(r, "read", R"({"path":"a","offset":"20","limit":null})")) ==
          R"({"path":"a","offset":20})");
    CHECK(json::serialize(args_of(r, "read", R"({"path":"a","offset":20.0})")) ==
          R"({"path":"a","offset":20})");
    CHECK(json::serialize(args_of(r, "bash", R"({"command":"x","background":"true"})")) ==
          R"({"command":"x","background":true})");
    CHECK(json::serialize(args_of(r, "web_search", R"({"queries":"[\"a\",\"b\"]"})")) ==
          R"({"queries":["a","b"]})");
    CHECK(json::serialize(args_of(r, "web_search", R"({"queries":"just one"})")) ==
          R"({"queries":["just one"]})");
}

TEST_CASE("stringified JSON arguments are parsed", "[tools][repair]") {
    const auto r = registry();
    auto rep = repair(r, "bash", json::value(R"({"command":"ls","silence_ms":"500"})"));
    REQUIRE(rep);
    CHECK(json::serialize(rep->args) == R"({"command":"ls","silence_ms":500})");
}

TEST_CASE("other harnesses' edit shapes become edits[]", "[tools][repair]") {
    const auto r = registry();
    // Compared as JSON values: object key order is not part of the contract.
    CHECK(json::value(args_of(
              r,
              "str_replace",
              R"({"file_path":"a.c","old_string":"x","new_string":"y","replace_all":"true"})")) ==
          json::parse(R"({"path":"a.c","edits":[{"old":"x","new":"y","all":true}]})"));
    CHECK(json::value(
              args_of(r, "edit", R"({"path":"a","edits":[{"oldString":"x","newString":"y"}]})")) ==
          json::parse(R"({"path":"a","edits":[{"old":"x","new":"y"}]})"));
}

TEST_CASE("a duplicate registration is an error, remove_prefix drops a server's tools",
          "[tools][registry]") {
    auto r = registry();
    CHECK_FALSE(r.add(echo("bash", R"({"type":"object"})")));
    REQUIRE(r.add(echo("mcp__gh__issues", R"({"type":"object"})")));
    REQUIRE(r.add(echo("mcp__gh__prs", R"({"type":"object"})")));
    REQUIRE(r.add(echo("mcp__db__query", R"({"type":"object"})")));
    r.remove_prefix("mcp__gh__");
    CHECK(r.find("mcp__gh__issues") == nullptr);
    CHECK(r.find("mcp__db__query") != nullptr);
    const auto defs = r.definitions();
    CHECK(defs.size() == 6);
    CHECK(defs[0].as_object().at("name") == "bash");
    CHECK(defs[0].as_object().contains("input_schema"));
}

TEST_CASE("the executor bounds a huge result and appends reminders", "[tools][executor]") {
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "big",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{}})"),
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           std::string s;
                           while (s.size() < 220'000UZ) { // 20,000 lines
                               s += "0123456789\n";
                           }
                           co_return ok(std::move(s));
                       }}));
    LocalExecutor exec(r);
    h.agent.reminders->push("task bg_1 exited=0");
    auto res = h.call(exec, "big", json::object{});
    CHECK_FALSE(res.is_error);
    CHECK(res.content.starts_with("output saved: "));
    CHECK(res.content.find("(20000 lines)") != std::string::npos);
    CHECK(res.content.ends_with("<lol-reminder>task bg_1 exited=0</lol-reminder>"));
    CHECK(std::filesystem::exists(h.dir / "tmp" / "lol" / "out" / "call_1.txt"));
}

TEST_CASE("the executor turns a repair failure and a throwing tool into error results",
          "[tools][executor]") {
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "boom",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{}})"),
                       .run = [](const Args& a, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string(a.at("missing").as_string()));
                       }}));
    LocalExecutor exec(r);
    auto unknown = h.call(exec, "nope", json::object{});
    CHECK(unknown.is_error);
    CHECK(unknown.content.starts_with("unknown tool nope"));
    auto thrown = h.call(exec, "boom", json::object{});
    CHECK(thrown.is_error);
    CHECK(thrown.content.starts_with("boom failed: "));
}

TEST_CASE("the step budget shows the first results and spills the rest", "[tools][executor]") {
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "kb40",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{}})"),
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string(40UZ * 1024, 'x'));
                       }}));
    LocalExecutor exec(r);
    StepBudget step;
    auto c1 = h.ctx();
    c1.step = &step;
    auto first = lol::test::run(h.io, exec.call("kb40", json::object{}, c1));
    auto c2 = h.ctx();
    c2.step = &step;
    auto second = lol::test::run(h.io, exec.call("kb40", json::object{}, c2));
    CHECK(first.content.size() == 40 * 1024);
    CHECK(second.content.starts_with("output saved: "));
}

TEST_CASE("StepBudget::take is all or nothing", "[tools][executor]") {
    StepBudget b(100);
    CHECK(b.take(60));
    CHECK_FALSE(b.take(50));
    CHECK(b.take(40));
    CHECK_FALSE(b.take(1));
}
