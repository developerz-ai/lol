#include "lol/simd/utf8.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/tool.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>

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

// The file that a result's "[left out: … saved to <path>; …]" note names.
std::filesystem::path saved_file(std::string_view content) {
    const auto at = content.find("saved to ");
    if (at == std::string_view::npos) {
        return {};
    }
    const auto from = at + 9;
    return content.substr(from, content.find(';', from) - from);
}

// n euro signs: three bytes each, so a cut at most byte counts lands inside one.
std::string euros(std::int64_t n) {
    std::string s;
    for (std::int64_t i = 0; i < n; ++i) {
        s += "\u20AC";
    }
    return s;
}

// A failing test run: 4,000 lines of debug output, then the one line that says what failed.
std::string noisy_failure() {
    std::string s = "exit=1 (900 ms)\n";
    for (int step = 1; step <= 4000; ++step) {
        s += std::format("debug: step {} of the fixture went fine\n", step);
    }
    return s + "ASSERTION FAILED: expected 3, got 4";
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
    // No string is made up for the retry: the field list is the answer.
    CHECK(rep.error() == R"(read: path must be string; you sent {"path":12})");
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
    CHECK(bad.error().find("Try:") == std::string::npos);
}

TEST_CASE("a corrected call keeps what was sent when the schema requires nothing",
          "[tools][repair]") {
    // web, pr, mcp and task: `Try: web {}`, and the good field was said to be invalid.
    Registry r;
    REQUIRE(r.add(echo("web", R"({"type":"object","properties":{"queries":{"type":"array",
        "items":{"type":"string"}},"question":{"type":"string"},"max":{"type":"integer"}}})")));
    const auto bad = repair(r, "web", json::parse(R"({"queries":["asio"],"max":"many"})"));
    REQUIRE_FALSE(bad);
    INFO(bad.error());
    CHECK(bad.error().contains(R"(Try: web {"queries":["asio"]})"));
    CHECK_FALSE(bad.error().contains("queries left out"));
    CHECK_FALSE(bad.error().contains("queries, max left out"));
    // Nothing of the call is any good: `{}` is valid, and says nothing.
    const auto none = repair(r, "web", json::parse(R"({"max":"many"})"));
    REQUIRE_FALSE(none);
    INFO(none.error());
    CHECK_FALSE(none.error().contains("Try:"));
}

TEST_CASE("every Try: is a call that validates and differs from the one sent", "[tools][repair]") {
    // `Try: grep {}` failed again: a suggestion that does not validate is not shown
    const auto r = registry();
    const std::vector<std::pair<std::string_view, std::string_view>> calls{
        {"read", R"({"path": 12})"},
        {"read", R"({})"},
        {"bash", R"({"script": "ls"})"},
        {"edit", R"({"path": "a", "edits": [{"old": "x"}]})"},
        {"edit", R"({"path": "a", "edits": [{"old": "x", "new": 1}]})"},
        {"todo", R"({"items": [{"text": "x"}]})"},
        {"web_search", R"({"queries": []})"},
        {"web_search", R"({})"},
    };
    for (const auto& [name, raw] : calls) {
        const auto sent = json::parse(raw);
        auto rep = repair(r, name, sent);
        INFO(name << " " << raw);
        REQUIRE_FALSE(rep);
        const auto at = rep.error().find(std::format(". Try: {} ", name));
        if (at == std::string::npos) {
            continue; // no suggestion: the error's field list is the answer
        }
        auto text = rep.error().substr(at + 7 + name.size());
        text = text.substr(0, text.find(" ("));
        const auto suggested = json::parse(text);
        INFO(text);
        CHECK(suggested != sent);
        CHECK(repair(r, name, suggested));
    }
    // nested items are repaired, not copied as they failed
    auto nested = repair(r, "todo", json::parse(R"({"items": [{"text": "x"}]})"));
    REQUIRE_FALSE(nested);
    CHECK(nested.error().find(R"(Try: todo {"items":[{"text":"x","status":)") != std::string::npos);
    // A missing text is asked for, never made up: `new: "…"` was a runnable edit that wrote an
    // ellipsis over the match.
    auto no_new = repair(r, "edit", json::parse(R"({"path": "a", "edits": [{"old": "x"}]})"));
    REQUIRE_FALSE(no_new);
    CHECK(no_new.error().find("Try:") == std::string::npos);
    CHECK(no_new.error().find("new") != std::string::npos);
    // nothing valid to offer: no Try at all
    auto none = repair(r, "web_search", json::parse(R"({"queries": []})"));
    REQUIRE_FALSE(none);
    CHECK(none.error().find("Try:") == std::string::npos);
}

TEST_CASE("call shapes from other harnesses are taken as lol's", "[tools][repair]") {
    Registry r;
    REQUIRE(r.add(echo("bash", R"({"type":"object","properties":{"command":{"type":"string"},
        "silence_ms":{"type":"integer"},"background":{"type":"boolean"},
        "description":{"type":"string"}},"required":["command"]})")));
    REQUIRE(r.add(echo("read", R"({"type":"object","properties":{"path":{"type":"string"},
        "offset":{"type":"integer"}},"required":["path"]})")));
    REQUIRE(r.add(echo("edit", R"({"type":"object","properties":{"path":{"type":"string"},
        "edits":{"type":"array","items":{"type":"object","properties":{"old":{"type":"string"},
        "new":{"type":"string"},"all":{"type":"boolean"}},"required":["old","new"]}}},
        "required":["path","edits"]})")));
    REQUIRE(r.add(echo("grep", R"({"type":"object","properties":{"pattern":{"type":"string"},
        "context":{"type":"integer"},"case_insensitive":{"type":"boolean"},
        "path":{"type":"string"},"glob":{"type":"string"},"max":{"type":"integer"}}})")));
    REQUIRE(r.add(echo("web", R"({"type":"object","properties":{"urls":{"type":"array",
        "items":{"type":"string"}},"queries":{"type":"array","items":{"type":"string"}},
        "question":{"type":"string"}}})")));
    REQUIRE(r.add(echo("todo", R"({"type":"object","properties":{"items":{"type":"array","items":{
        "type":"object","properties":{"text":{"type":"string"},"status":{"type":"string",
        "enum":["pending","in_progress","done","dropped"]}},"required":["text","status"]}}},
        "required":["items"]})")));
    REQUIRE(r.add(echo("skill", R"({"type":"object","properties":{"name":{"type":"string"}},
        "required":["name"]})")));
    REQUIRE(r.add(echo("write", R"({"type":"object","properties":{"path":{"type":"string"},
        "content":{"type":"string"}},"required":["path","content"]})")));
    const auto check = [&](std::string_view name,
                           std::string_view raw,
                           std::string_view tool,
                           std::string_view args) {
        auto rep = repair(r, name, json::parse(raw));
        INFO(name << " " << raw << (rep ? "" : " → " + rep.error()));
        REQUIRE(rep);
        CHECK(rep->tool->name == tool);
        CHECK(json::value(rep->args) == json::parse(args)); // key order aside
    };
    check("MultiEdit",
          R"({"file_path":"a","edits":[{"old_string":"x","new_string":"y","replace_all":true}]})",
          "edit",
          R"({"path":"a","edits":[{"old":"x","new":"y","all":true}]})");
    check("WebFetch",
          R"({"url":"https://x.test","prompt":"the price"})",
          "web",
          R"({"urls":["https://x.test"],"question":"the price"})");
    check("WebSearch", R"({"query":"boost asio"})", "web", R"({"queries":["boost asio"]})");
    check("TodoWrite",
          R"({"todos":[{"content":"ship","status":"completed"}]})",
          "todo",
          R"({"items":[{"text":"ship","status":"done"}]})");
    check("ls", R"({"path":"src"})", "read", R"({"path":"src"})");
    check("Read", R"({"file_path":"a","start_line":40})", "read", R"({"path":"a","offset":40})");
    check("Grep",
          R"({"pattern":"x","-i":true,"-C":2,"head_limit":20})",
          "grep",
          R"({"pattern":"x","case_insensitive":true,"context":2,"max":20})");
    check("Bash",
          R"({"command":"make","run_in_background":true})",
          "bash",
          R"({"command":"make","background":true})");
    check("Skill", R"({"skill":"release"})", "skill", R"({"name":"release"})");
    check("grep_search",
          R"({"pattern":"x","include":"*.ts","dir_path":"src","-A":1,"-B":3,"max_results":9})",
          "grep",
          R"({"pattern":"x","glob":"*.ts","path":"src","context":3,"max":9})");
    check("run_terminal_cmd",
          R"({"command":"make","is_background":true,"explanation":"build it"})",
          "bash",
          R"({"command":"make","background":true,"description":"build it"})");
    check("read_file", R"({"target_file":"a"})", "read", R"({"path":"a"})");
    check("web",
          R"({"queries":[{"text":"boost asio","status":"pending"},"beast"]})",
          "web",
          R"({"queries":["boost asio","beast"]})"); // a list of texts in the todo list's shape
    check("create_file",
          R"({"file_path":"a","content":"x"})",
          "write",
          R"({"path":"a","content":"x"})");
    check("list_directory", R"({"path":"src"})", "read", R"({"path":"src"})");
    check("update_plan",
          R"({"plan":[{"step":"ship","status":"in_progress"}]})",
          "todo",
          R"({"items":[{"text":"ship","status":"in_progress"}]})");
    // What grep does anyway, or cannot: dropped, and said.
    auto shown =
        repair(r, "Grep", json::parse(R"({"pattern":"x","output_mode":"content","-n":true})"));
    REQUIRE(shown);
    CHECK(json::serialize(shown->args) == R"({"pattern":"x"})");
    CHECK(shown->note == "[output_mode ignored: the matching lines are always given, by file]\n"
                         "[-n ignored: lines are always numbered]");
    check("Write", R"({"file_path":"a","content":"x"})", "write", R"({"path":"a","content":"x"})");
    // `timeout` means nothing to a command with no wall clock: dropped, and said
    auto timed = repair(r, "bash", json::parse(R"({"command":"make","timeout":600000})"));
    REQUIRE(timed);
    CHECK(json::serialize(timed->args) == R"({"command":"make"})");
    CHECK(timed->note.starts_with("[timeout ignored: "));
    // on a tool without silence_ms it is still an unknown field
    CHECK_FALSE(repair(r, "read", json::parse(R"({"path":"a","timeout":5})")));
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
    CHECK(read_file(saved_file(res.content)).value_or("") == std::string(70UZ * 1024, 'y'));
}

TEST_CASE("a later call under the same id leaves an earlier result's file alone",
          "[tools][executor]") {
    // Some providers number the calls of each reply anew ("call_0"), and the agents and sessions of
    // a checkout share its scratch dir: the file that one result named held another's text.
    lol::test::ToolHarness h;
    h.agent.name = "main";
    Registry r;
    REQUIRE(r.add(Tool{.name = "fill",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{"with":{"type":"string"}},
                           "required":["with"]})"),
                       .run = [](const Args& a, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string(70UZ * 1024, a.at("with").as_string().front()));
                       }}));
    LocalExecutor exec(r);
    const auto saved_by = [&](std::string_view with) {
        auto ctx = h.ctx();
        ctx.call_id = "functions.fill:0";
        return saved_file(
            lol::test::run(h.io, exec.call("fill", json::object{{"with", with}}, ctx)).content);
    };
    const auto first = saved_by("a");
    const auto second = saved_by("b");
    CHECK(first != second);
    const auto holds = [](const std::filesystem::path& file, char c) {
        return read_file(file).value_or("") == std::string(70UZ * 1024, c);
    };
    CHECK(holds(first, 'a'));
    CHECK(holds(second, 'b'));
    CHECK(first == h.dir / "tmp/lol/out/main-functions_fill_0-1.txt"); // tells whose it is
}

TEST_CASE("a call id with path parts never leaves the spill directory", "[tools][repair]") {
    lol::test::ToolHarness h;
    h.agent.name = "worker:src/ui";
    auto ctx = h.ctx();
    ctx.call_id = "../../escape";
    const auto p = save_result(ctx, "out", "text");
    REQUIRE(p);
    CHECK(*p == h.dir / "tmp/lol/out/worker_src_ui-______escape-1.txt");
    CHECK(readable_stem(std::string(300, 'a')).size() == 64); // no name is too long to create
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

TEST_CASE("web: `look` as models send it opens the page", "[tools][repair]") {
    Registry r;
    REQUIRE(r.add(web_tool()));
    // The address in `look`, `true` and "mobile" were refused, and cost a turn each.
    for (const auto& [sent, meant] : std::vector<std::pair<std::string_view, std::string_view>>{
             {R"({"look":"http://localhost:3000/a"})",
              R"({"urls":["http://localhost:3000/a"],"look":"desktop"})"},
             {R"({"url":"localhost:3000","look":"localhost:3000"})",
              R"({"urls":["localhost:3000"],"look":"desktop"})"},
             {R"({"urls":["a.example"],"look":"b.example"})",
              R"({"urls":["a.example","b.example"],"look":"desktop"})"},
             {R"({"urls":["a.example"],"look":true})",
              R"({"urls":["a.example"],"look":"desktop"})"},
             {R"({"urls":["a.example"],"look":false})", R"({"urls":["a.example"]})"},
             {R"({"urls":["a.example"],"look":["desktop","phone"]})",
              R"({"urls":["a.example"],"look":"both"})"},
             {R"({"urls":["a.example"],"look":"mobile"})",
              R"({"urls":["a.example"],"look":"phone"})"},
             {R"({"urls":["a.example"],"look":["mobile"]})",
              R"({"urls":["a.example"],"look":"phone"})"},
             {R"({"look":["localhost:3000"]})",
              R"({"urls":["localhost:3000"],"look":"desktop"})"}}) {
        INFO(sent);
        CHECK(args_of(r, "web", sent) == json::parse(meant).as_object());
    }
    const auto tablet = repair(r, "web", json::parse(R"({"urls":["a.example"],"look":"tablet"})"));
    REQUIRE_FALSE(tablet);
    CHECK(tablet.error().contains(R"(look must be one of ["desktop","phone","both"])"));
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

TEST_CASE("the executor hands the model UTF-8 only", "[tools][executor]") {
    // `cat` of a Latin-1 file: a strict API answers 400 to the raw byte, and lol.db can no longer
    // parse the row
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "latin1",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{}})"),
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string("caf\xe9 cr\xe8me"));
                       }}));
    LocalExecutor exec(r);
    const auto res = h.call(exec, "latin1", json::object{});
    CHECK(res.content == "caf\uFFFD cr\uFFFDme");
}

TEST_CASE("a result cut to fit is cut between characters", "[tools][executor]") {
    // Spill fails, so the result is cut: by the cap, then by what is left of the step. Neither cut
    // may split a three-byte character.
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "euros",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{"n":{"type":"integer"}},
                           "required":["n"]})"),
                       .run = [](const Args& a, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(euros(a.at("n").as_int64()));
                       }}));
    put(h.dir, "tmp/lol/out", "a file where the spill dir should be");
    LocalExecutor exec(r);
    StepBudget step(30UZ * 1024); // the first result leaves ~20 KB of it
    auto ctx = h.ctx();
    ctx.step = &step;
    const auto over_cap =
        lol::test::run(h.io, exec.call("euros", json::object{{"n", 20'000}}, ctx));
    CHECK(over_cap.content.find("saving it failed") != std::string::npos);
    CHECK(lol::simd::valid_utf8(over_cap.content) == over_cap.content);
    // under the result cap, over what the first left of the step
    const auto over_step =
        lol::test::run(h.io, exec.call("euros", json::object{{"n", 9'001}}, ctx));
    CHECK(over_step.content.size() < 9'001UZ * 3);
    CHECK(lol::simd::valid_utf8(over_step.content) == over_step.content);
}

TEST_CASE("a noisy result over the cap keeps its head and its verdict at the end",
          "[tools][executor]") {
    // 4,000 debug lines, then the line that says what failed: the model must see that line
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "noisy",
                       .description = "",
                       .schema = schema(R"({"type":"object","properties":{}})"),
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return fail(noisy_failure());
                       }}));
    LocalExecutor exec(r);
    const auto res = h.call(exec, "noisy", json::object{});
    INFO(res.content);
    CHECK(res.content.starts_with("exit=1 (900 ms)\ndebug: step 1 of"));
    CHECK(res.content.find("ASSERTION FAILED: expected 3, got 4") != std::string::npos);
    CHECK(res.content.find("[left out: ") != std::string::npos);
    CHECK(res.content.find(" of 4002; saved to ") != std::string::npos);
    CHECK(res.content.find(R"("offset": )") != std::string::npos);
    CHECK(res.content.size() < 11UZ * 1024);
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
    h.agent.name = "main";
    auto res = h.call(exec, "big", json::object{});
    CHECK_FALSE(res.is_error);
    CHECK(res.content.starts_with("0123456789\n")); // the head stays, then what was left out
    CHECK(res.content.find(" of 20000; saved to ") != std::string::npos);
    CHECK(res.content.ends_with("<lol-reminder>task bg_1 exited=0</lol-reminder>"));
    CHECK(std::filesystem::exists(h.dir / "tmp" / "lol" / "out" / "main-call_1-1.txt"));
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
    // what is left of the step: the head and tail of the second, the rest saved and named
    CHECK(second.content.contains("[left out: "));
    CHECK(second.content.contains("; saved to "));
    CHECK(first.content.size() + second.content.size() <= kStepCapBytes);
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
    CHECK(res.content.starts_with("exit=0 (12 ms)\n"));
    CHECK(res.content.contains("[left out: "));
}
