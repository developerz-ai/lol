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

TEST_CASE("unrepairable args return the error with a corrected call", "[tools][repair]") {
    const auto r = registry();
    auto rep = repair(r, "read", json::parse(R"({"path": 12})"));
    REQUIRE_FALSE(rep);
    CHECK(rep.error() ==
          R"(read: path must be string; you sent {"path":12}. Try: read {"path":"…"})");
    // A long call is cut on a character boundary, never inside a UTF-8 sequence.
    std::string accents;
    for (int i = 0; i < 200; ++i) {
        accents += "\u00e9"; // é: two bytes, so a 300-byte cut lands inside one
    }
    auto wide = repair(r, "read", json::object{{"path", 12}, {"note", accents}});
    REQUIRE_FALSE(wide);
    CHECK(wide.error().find("\xC3\xE2\x80\xA6") == std::string::npos);     // no lone lead byte
    CHECK(wide.error().find("\xC3\xA9\xE2\x80\xA6") != std::string::npos); // whole é, then …
    // A stray key whose value fits the missing field is offered as that field.
    auto stray = repair(r, "read", json::parse(R"({"file": "a.cpp"})"));
    REQUIRE_FALSE(stray);
    CHECK(stray.error().ends_with(R"(Try: read {"path":"a.cpp"})"));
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

TEST_CASE("a corrected call keeps the valid optional fields that were sent", "[tools][repair]") {
    const auto r = registry();
    // A typo beside a valid offset: the retry still reads from line 40, not from the top.
    auto typo = repair(r, "read", json::parse(R"({"path":"a.cpp","offset":40,"typo":1})"));
    REQUIRE_FALSE(typo);
    CHECK(typo.error().ends_with(R"(Try: read {"path":"a.cpp","offset":40})"));
    // An optional sent invalid is left out, never offered back.
    auto bad = repair(r, "read", json::parse(R"({"path":12,"offset":"x"})"));
    REQUIRE_FALSE(bad);
    CHECK(bad.error().ends_with(R"(Try: read {"path":"…"})"));
}

TEST_CASE("a corrected call shows a huge value cut and leaves it out of the retry",
          "[tools][repair]") {
    const auto r = registry();
    const std::string big(4UZ * 1024 * 1024, 'x');
    auto rep = repair(r, "bash", json::object{{"command", big}, {"typo", 1}});
    REQUIRE_FALSE(rep);
    INFO(rep.error().substr(0, 600));
    CHECK(rep.error().size() < 1024);
    CHECK(rep.error().find(std::string(120, 'x') + "…") != std::string::npos);
    // the suggestion is runnable: never the cut value, nor a placeholder in its place
    CHECK(rep.error().ends_with(R"(Try: bash {}, with command as you sent it)"));
}

TEST_CASE("a corrected call names each big field to send again as it was", "[tools][repair]") {
    const auto r = registry();
    const std::string body(500, 'y');
    auto rep =
        repair(r,
               "edit",
               json::object{{"path", "a.cpp"},
                            {"edits", json::array{json::object{{"old", body}, {"new", "z"}}}},
                            {"typo", 1}});
    REQUIRE_FALSE(rep);
    CHECK(rep.error().ends_with(R"(Try: edit {"path":"a.cpp"}, with edits as you sent it)"));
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

TEST_CASE("a null at a required field stays an error that names it", "[tools][repair]") {
    const auto r = registry();
    const auto top = repair(r, "bash", json::parse(R"({"command":null})"));
    REQUIRE_FALSE(top);
    CHECK(top.error().find("command is null, but it is required") != std::string::npos);
    const auto nested =
        repair(r, "todo", json::parse(R"({"items":[{"text":null,"status":"done"}]})"));
    REQUIRE_FALSE(nested);
    CHECK(nested.error().find("text is null, but it is required") != std::string::npos);
}

TEST_CASE("null means absent for optional fields at any depth", "[tools][repair]") {
    const auto r = registry();
    CHECK(json::value(
              args_of(r, "edit", R"({"path":"a","edits":[{"old":"x","new":"y","all":null}]})")) ==
          json::parse(R"({"path":"a","edits":[{"old":"x","new":"y"}]})"));
    CHECK(json::serialize(
              args_of(r, "bash", R"({"command":"ls","silence_ms":null,"background":null})")) ==
          R"({"command":"ls"})");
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

TEST_CASE("a string that parses as a scalar stays a string for an array of strings",
          "[tools][repair]") {
    const auto r = registry();
    CHECK(json::serialize(args_of(r, "web_search", R"({"queries":"2026"})")) ==
          R"({"queries":["2026"]})");
    CHECK(json::serialize(args_of(r, "web_search", R"({"queries":"true"})")) ==
          R"({"queries":["true"]})");
}

TEST_CASE("an integer no int64 holds is an argument error, never a conversion", "[tools][repair]") {
    const auto r = registry();
    for (const auto* args : {R"({"path":"a","offset":1e30})",
                             R"({"path":"a","offset":-1e20})",
                             R"({"path":"a","offset":18446744073709551615})"}) {
        INFO(args);
        auto rep = repair(r, "read", json::parse(args));
        REQUIRE_FALSE(rep);
        CHECK(rep.error().find("offset is out of range") != std::string::npos);
    }
    CHECK_FALSE(repair(r, "read", json::parse(R"({"path":"a","offset":2.5})")));
}

TEST_CASE("undeclared fields: refused, unless the schema opens them with additionalProperties",
          "[tools][repair]") {
    Registry r;
    REQUIRE(r.add(echo("strict", R"({"type":"object","properties":{}})")));
    REQUIRE(
        r.add(echo("open", R"({"type":"object","properties":{},"additionalProperties":true})")));
    REQUIRE(r.add(echo("typed", R"({"type":"object","properties":{},
        "additionalProperties":{"type":"integer"}})")));
    REQUIRE(r.add(echo("flags", R"({"type":"object","properties":{"value":true,"never":false}})")));
    REQUIRE(r.add(echo("bare", R"({"type":"object","additionalProperties":{"type":"integer"}})")));
    REQUIRE(r.add(echo("closed", R"({"type":"object","additionalProperties":false})")));
    auto strict = repair(r, "strict", json::parse(R"({"q":"x"})"));
    REQUIRE_FALSE(strict);
    CHECK(strict.error().find("unknown field q") != std::string::npos);
    CHECK(repair(r, "open", json::parse(R"({"q":"x","n":1})")));
    CHECK(repair(r, "typed", json::parse(R"({"n":1})")));
    CHECK_FALSE(repair(r, "typed", json::parse(R"({"n":"x"})")));
    // no `properties` at all: additionalProperties still holds every field
    CHECK_FALSE(repair(r, "bare", json::parse(R"({"n":"x"})")));
    CHECK(repair(r, "bare", json::parse(R"({"n":1})")));
    CHECK_FALSE(repair(r, "closed", json::parse(R"({"n":1})")));
    CHECK(repair(r, "flags", json::parse(R"({"value":{"any":"thing"}})")));
    auto never = repair(r, "flags", json::parse(R"({"never":1})"));
    REQUIRE_FALSE(never);
    CHECK(never.error().find("never is not allowed") != std::string::npos);
}

TEST_CASE("a step's budget bounds a result whose spill fails, note included", "[tools][repair]") {
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "big",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{}})"),
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string(40UZ * 1024, 'x'));
                       }}));
    put(h.dir, "tmp/lol/out", "a file where the spill dir should be");
    LocalExecutor exec(r);
    StepBudget step;
    auto ctx = h.ctx();
    ctx.step = &step;
    const auto first = lol::test::run(h.io, exec.call("big", json::object{}, ctx));
    const auto second = lol::test::run(h.io, exec.call("big", json::object{}, ctx));
    const auto third = lol::test::run(h.io, exec.call("big", json::object{}, ctx));
    CHECK(first.content.size() == 40UZ * 1024);
    CHECK(second.content.find("saving it failed") != std::string::npos);
    // the third finds the step spent: it may not reuse what the second already returned
    CHECK(first.content.size() + second.content.size() + third.content.size() <= kStepCapBytes);
}

TEST_CASE("a result over the cap whose spill fails is cut to what is left of the step",
          "[tools][repair]") {
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "sized",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{"kb":{"type":"integer"}},
                           "required":["kb"]})"),
                       .run = [](const Args& a, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string(
                               static_cast<std::size_t>(a.at("kb").as_int64()) * 1024, 'z'));
                       }}));
    put(h.dir, "tmp/lol/out", "a file where the spill dir should be");
    LocalExecutor exec(r);
    StepBudget step;
    auto ctx = h.ctx();
    ctx.step = &step;
    const auto first = lol::test::run(h.io, exec.call("sized", json::object{{"kb", 40}}, ctx));
    const auto second = lol::test::run(h.io, exec.call("sized", json::object{{"kb", 70}}, ctx));
    CHECK(first.content.size() == 40UZ * 1024);
    CHECK(second.content.find("saving it failed") != std::string::npos);
    CHECK(first.content.size() + second.content.size() <= kStepCapBytes);
    CHECK(step.left() == kStepCapBytes - first.content.size() - second.content.size());
}

TEST_CASE("a result over the cap with the step budget spent is spilled once, whole",
          "[tools][repair]") {
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "huge",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{}})"),
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string(70UZ * 1024, 'y'));
                       }}));
    LocalExecutor exec(r);
    StepBudget step(0);
    auto ctx = h.ctx();
    ctx.step = &step;
    const auto res = lol::test::run(h.io, exec.call("huge", json::object{}, ctx));
    REQUIRE(res.content.starts_with("[left out: "));
    const auto from = res.content.find("saved to ") + 9;
    const auto path = res.content.substr(from, res.content.find(';', from) - from);
    CHECK(slurp(h.dir, std::filesystem::path(path).lexically_relative(h.dir.path()).string()) ==
          std::string(70UZ * 1024, 'y'));
}

TEST_CASE("a call id with path parts never leaves the spill directory", "[tools][repair]") {
    lol::test::TempDir dir;
    auto p = spill_text(dir / "out", "../../escape", "text");
    REQUIRE(p);
    CHECK(p->parent_path() == dir / "out");
    CHECK(p->filename().string().starts_with("id-"));
    CHECK(safe_stem("call_01-ab") == "call_01-ab");
    CHECK(safe_stem("../x") == safe_stem("../x")); // stable
    CHECK(safe_stem("") != "");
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

TEST_CASE("a duplicate registration is an error; definitions keep the order", "[tools][registry]") {
    auto r = registry();
    CHECK_FALSE(r.add(echo("bash", R"({"type":"object"})")));
    REQUIRE(r.add(echo("extra", R"({"type":"object"})")));
    const auto defs = r.definitions();
    CHECK(defs.size() == 6);
    CHECK(defs[5].as_object().at("name") == "extra");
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
    CHECK(res.content.starts_with("[left out: 20000 lines, saved to "));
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
    CHECK(second.content.starts_with("[left out: "));
}

TEST_CASE("StepBudget::take is all or nothing", "[tools][executor]") {
    StepBudget b(100);
    CHECK(b.take(60));
    CHECK_FALSE(b.take(50));
    CHECK(b.take(40));
    CHECK_FALSE(b.take(1));
}

TEST_CASE("StepBudget::take_up_to grants each byte once", "[tools][executor]") {
    StepBudget b(100);
    CHECK(b.take_up_to(60) == 60);
    CHECK(b.take_up_to(60) == 40); // only what is left
    CHECK(b.take_up_to(60) == 0);  // a parallel second caller gets nothing, not the same 40
    CHECK(b.left() == 0);
}

TEST_CASE("executor: a command whose output is saved to a file still says how it ended",
          "[tools][executor]") {
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "bash",
                       .description = "d",
                       .schema = {{"type", "object"}, {"properties", json::object{}}},
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok("exit=0 (12 ms)\n" + std::string(70UZ * 1024, 'y'));
                       }}));
    LocalExecutor exec(r);
    const auto res = h.call(exec, "bash", json::object{});
    CHECK(res.content.starts_with("exit=0 (12 ms)\n[left out: "));
}
