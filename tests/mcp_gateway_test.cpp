// The MCP gateway (contracts § 9): four constant tools, lazy dial, one id spelling, refusals that
// repair, spilled results behind handles, and per-turn loop guards.

#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <string>
#include <vector>

using namespace lol::tools;
using namespace lol::tools::mcp;
using lol::test::fake_stdio;
using namespace std::chrono_literals;
namespace json = boost::json;

namespace {

ManagerOptions fast_options() {
    ManagerOptions o;
    o.cwd = std::filesystem::current_path();
    o.connect_deadline = 10s;
    o.call_timeout = 10s;
    o.backoff_min = 50ms;
    o.backoff_max = 200ms;
    o.cold_backoff = 50ms;
    o.stdio = {.exit_wait = 300ms, .kill_grace = 300ms};
    return o;
}

bool has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

// A harness whose Manager runs the fake server(s) and whose gateway tools are at hand by name.
struct Gate {
    lol::test::ToolHarness h;
    Manager m{h.io.get_executor(), fast_options(), nullptr, nullptr};
    std::vector<Tool> tools;

    explicit Gate(std::vector<ServerConfig> servers, Tier tier = Tier::main) {
        m.start(std::move(servers));
        REQUIRE(lol::test::run_until(h.io, [this] { return m.settled(); }));
        tools = gateway_tools(m, tier);
    }

    Gate(const Gate&) = delete;
    Gate& operator=(const Gate&) = delete;
    Gate(Gate&&) = delete;
    Gate& operator=(Gate&&) = delete;

    ~Gate() { lol::test::run(h.io, m.shutdown()); }

    ToolResult call(std::string_view name, json::object args) {
        const auto t = std::ranges::find(tools, name, &Tool::name);
        REQUIRE(t != tools.end());
        return h.call(*t, std::move(args));
    }
};

std::string definitions(const std::vector<Tool>& tools) {
    Registry reg;
    for (const auto& t : tools) {
        REQUIRE(reg.add(t));
    }
    return json::serialize(reg.definitions());
}

} // namespace

TEST_CASE("mcp gateway: refusals say how to repair the call", "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")});
    auto r = g.call("mcp_call", {{"server", "fake"}, {"tool", "<tool_name>"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "copy a name from mcp_list_tools"));
    r = g.call("mcp_call", {{"server", "fake"}, {"tool", "read"}});
    CHECK(r.content == "`read` is a lol tool: call it directly");
    r = g.call("mcp_call", {{"server", "fake"}, {"tool", "fake.echo"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "no tool `fake.echo` on `fake`"));
    CHECK(has(r.content, "put the server in `server` and the tool in `tool`"));
    r = g.call("mcp_call", {{"server", "fake"}, {"tool", "nope"}});
    CHECK(r.content == "no tool `nope` on `fake`; `mcp_list_tools {server: \"fake\"}` lists them");
    r = g.call("mcp_call", {{"server", "jira"}, {"tool", "echo"}});
    CHECK(has(r.content, "no MCP server `jira`; servers: fake"));
    r = g.call("mcp_call", {{"server", "fake"}, {"tool", "echo"}, {"args", "text"}});
    CHECK(has(r.content, "args must be an object"));
    r = g.call("mcp_describe_tools", {{"tools", json::array{json::object{{"server", "fake"}}}}});
    CHECK(r.is_error);
    CHECK(has(r.content, "each entry needs server and tool"));
}

TEST_CASE("mcp gateway: no server is dialled until a gateway call needs it",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::TempDir notes_dir;
    const auto notes = notes_dir.path() / "notes.jsonl";
    Gate g({fake_stdio("fake", {{"FAKE_MCP_NOTES", notes.string()}})});
    CHECK_FALSE(std::filesystem::exists(notes)); // never initialized: never spawned
    const auto r = g.call("mcp_list_tools", {});
    CHECK_FALSE(r.is_error);
    CHECK(std::filesystem::exists(notes)); // notifications/initialized arrived
}

TEST_CASE("mcp gateway: the four definitions do not move with what is connected",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager empty(h.io.get_executor(), fast_options(), nullptr, nullptr);
    const auto none = definitions(gateway_tools(empty, Tier::main));

    Gate g({fake_stdio("one"),
            fake_stdio("two", {{"FAKE_MCP_EXTRA", "40"}}),
            fake_stdio("three", {{"FAKE_MCP_EXTRA", "100"}})});
    REQUIRE_FALSE(g.call("mcp_list_tools", {}).is_error); // every server connected and listed
    CHECK(definitions(gateway_tools(g.m, Tier::main)) == none);
    CHECK(definitions(gateway_tools(g.m, Tier::read_only)) == none);
    std::vector<std::string> names;
    for (const auto& t : g.tools) {
        names.push_back(t.name);
    }
    CHECK(names == std::vector<std::string>{
                       "mcp_list_tools", "mcp_describe_tools", "mcp_call", "mcp_fetch_result"});
}

TEST_CASE("mcp gateway: {} lists every server; a filter miss names what is connected",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake"), fake_stdio("Other-Server", {{"FAKE_MCP_EXTRA", "2"}})});
    const auto miss = g.call("mcp_list_tools", {{"query", "zzz"}});
    CHECK_FALSE(miss.is_error);
    CHECK(miss.content ==
          "no tool matches `zzz`; connected: fake (8 tools), other_server (10 tools)");

    const auto all = g.call("mcp_list_tools", {});
    CHECK(has(all.content, "fake (ready, 8 tools)\n"));
    CHECK(has(all.content, "other_server (ready, 10 tools)\n"));
    CHECK(has(all.content, "  echo — Echo the arguments back. ()\n"));
    CHECK(has(all.content, "  t1 — Generated tool 1. ()\n"));

    const auto one = g.call("mcp_list_tools", {{"server", "other-server"}, {"query", "t"}});
    CHECK_FALSE(has(one.content, "fake ("));
    CHECK(has(one.content, "other_server (ready, 10 tools)"));

    const auto capped = g.call("mcp_list_tools", {{"limit", 3}});
    CHECK(has(capped.content, "… 15 more; narrow with query or server"));
    CHECK(g.call("mcp_list_tools", {{"limit", 0}}).is_error);
}

TEST_CASE("mcp gateway: describe batches schemas; call uses the listed ids verbatim",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")});
    const auto d = g.call("mcp_describe_tools",
                          {{"tools",
                            json::array{json::object{{"server", "fake"}, {"tool", "echo"}},
                                        json::object{{"server", "fake"}, {"tool", "nope"}}}}});
    CHECK_FALSE(d.is_error); // one of two found: the result, with the miss named in it
    CHECK(
        has(d.content, "## fake · echo\nEcho the arguments back.\nSecond line.\ninput schema: {"));
    CHECK(has(d.content, "## fake · nope\nerror: no tool `nope` on `fake`"));

    const auto r =
        g.call("mcp_call", {{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", "hi"}}}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "[mcp fake · echo]\n{\"text\": \"hi\"}");
    const auto failed = g.call("mcp_call", {{"server", "fake"}, {"tool", "fail"}});
    CHECK(failed.is_error);
    CHECK(failed.content == "[mcp fake · fail]\nit broke");
}

TEST_CASE("mcp gateway: a large result is kept under a handle and paged",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake", {{"FAKE_MCP_ROWS", "1"}})});
    auto missing = g.call("mcp_fetch_result", {{"handle", "r9"}});
    CHECK(missing.content == "no handle `r9`; handles this session: none yet");

    const auto big = g.call("mcp_call", {{"server", "fake"}, {"tool", "big"}});
    CHECK_FALSE(big.is_error);
    CHECK(big.content.size() < 4 * 1024);
    CHECK(has(big.content, "result kept as r1 (80000 bytes): text, 1 lines"));
    auto page = g.call("mcp_fetch_result", {{"handle", "r1"}, {"chunk", 2}});
    CHECK(page.content.starts_with("r1 · chunk 2 of 2\nxxx"));
    CHECK(g.call("mcp_fetch_result", {{"handle", "r1"}, {"chunk", 3}}).content ==
          "chunk 3: r1 has 2 chunks of 48 KB (1–2)");
    CHECK(has(g.call("mcp_fetch_result", {{"handle", "r1"}, {"path", "a"}}).content,
              "r1 is text, not JSON"));

    const auto rows =
        g.call("mcp_call", {{"server", "fake"}, {"tool", "rows"}, {"args", {{"count", 2000}}}});
    CHECK(has(rows.content, "result kept as r2"));
    CHECK(has(rows.content, "JSON array of 2000; element fields: id, kind, name"));
    page = g.call("mcp_fetch_result",
                  {{"handle", "r2"},
                   {"where", {{"kind", "odd"}}},
                   {"fields", json::array{"id"}},
                   {"offset", 1},
                   {"limit", 2}});
    CHECK(page.content == "r2 · elements 1–3 of 1000\n[{\"id\":3},{\"id\":5}]");
    page = g.call("mcp_fetch_result", {{"handle", "r2"}, {"path", "7.name"}});
    CHECK(page.content == "r2 · 7.name\n\"row 7\"");
    page = g.call("mcp_fetch_result", {{"handle", "r2"}, {"path", "7.nope"}});
    CHECK(page.is_error);
    CHECK(page.content == "path: no key `nope` at `7`; keys: id, kind, name");
    missing = g.call("mcp_fetch_result", {{"handle", "r9"}});
    CHECK(missing.content == "no handle `r9`; handles this session: r1, r2");
}

TEST_CASE("mcp gateway: a page stays under the executor's cap and holds whole elements only",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake", {{"FAKE_MCP_ROWS", "1"}})});
    REQUIRE(has(g.call("mcp_call", {{"server", "fake"}, {"tool", "big"}}).content, "r1"));
    REQUIRE(
        has(g.call("mcp_call", {{"server", "fake"}, {"tool", "rows"}, {"args", {{"count", 2000}}}})
                .content,
            "r2"));
    // The executor saves anything over its cap to a file: a page must stay under it.
    CHECK(g.call("mcp_fetch_result", {{"handle", "r1"}}).content.size() <= kResultCapBytes);

    std::int64_t next = 0;
    int pages = 0;
    while (next < 2000) {
        const auto page = g.call("mcp_fetch_result", {{"handle", "r2"}, {"offset", next}});
        REQUIRE_FALSE(page.is_error);
        REQUIRE(page.content.size() <= kResultCapBytes);
        const auto open = page.content.find("\n[");
        const auto close = page.content.find("]", open);
        const auto rows = json::parse(page.content.substr(open + 1, close - open));
        REQUIRE_FALSE(rows.as_array().empty());
        CHECK(rows.as_array().front().at("id").as_int64() == next);
        next += std::ssize(rows.as_array()); // no element is skipped or repeated
        CHECK(has(page.content, std::format("next: offset {}", next)) == (next < 2000));
        ++pages;
    }
    CHECK(pages > 1);

    REQUIRE(has(
        g.call("mcp_call",
               {{"server", "fake"}, {"tool", "rows"}, {"args", {{"count", 1}, {"pad", 60'000}}}})
            .content,
        "r3"));
    const auto wide = g.call("mcp_fetch_result", {{"handle", "r3"}, {"limit", 1}});
    CHECK(wide.is_error);
    CHECK(has(wide.content, "element 0 alone is over 48 KB"));
}

TEST_CASE("mcp gateway: a server's own tool named like a lol tool is found and run",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("server-id", {{"FAKE_MCP_TOOL", "read"}})});
    const json::object read{{"server", "server_id"}, {"tool", "read"}};
    CHECK(g.call("mcp_call", read).content == "[mcp server_id · read]\n{}");
    CHECK(has(g.call("mcp_describe_tools", {{"tools", json::array{read}}}).content,
              "## server_id · read\nNamed by the test."));
}

TEST_CASE("mcp gateway: repeated calls and pages are warned, then refused, per turn",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")});
    const json::object same{{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", "a"}}}};
    CHECK_FALSE(has(g.call("mcp_call", same).content, "note:"));
    CHECK_FALSE(has(g.call("mcp_call", same).content, "note:"));
    CHECK(has(g.call("mcp_call", same).content, "note: this exact call ran 3 times this turn"));
    CHECK_FALSE(g.call("mcp_call", same).is_error);
    const auto refused = g.call("mcp_call", same);
    CHECK(refused.is_error);
    CHECK(has(refused.content, "already ran 4 times this turn"));
    ++g.h.agent.turn; // the next user message: counts start over
    CHECK_FALSE(g.call("mcp_call", same).is_error);

    REQUIRE(has(g.call("mcp_call", {{"server", "fake"}, {"tool", "big"}}).content, "r1"));
    for (int i = 1; i <= 20; ++i) {
        REQUIRE_FALSE(has(g.call("mcp_fetch_result", {{"handle", "r1"}}).content, "note:"));
    }
    for (int i = 21; i <= 40; ++i) {
        REQUIRE(has(g.call("mcp_fetch_result", {{"handle", "r1"}}).content, "note:"));
    }
    CHECK(g.call("mcp_fetch_result", {{"handle", "r1"}}).is_error);
}

TEST_CASE("mcp gateway: a read-only agent runs only readOnlyHint tools",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")}, Tier::read_only);
    const auto refused = g.call("mcp_call", {{"server", "fake"}, {"tool", "fail"}});
    CHECK(refused.is_error);
    CHECK(has(refused.content, "not marked read-only (readOnlyHint)"));
    CHECK(has(refused.content, "report it to the main agent"));
    CHECK_FALSE(g.call("mcp_call", {{"server", "fake"}, {"tool", "echo"}}).is_error);
    const auto list = g.call("mcp_list_tools", {});
    CHECK(has(list.content, "  slow — Sleep for `seconds`. () · not read-only: main only\n"));
    CHECK(has(list.content, "  echo — Echo the arguments back. ()\n"));
}
