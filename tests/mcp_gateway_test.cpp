// The MCP gateway (contracts § 9): four constant tools, lazy dial, one id spelling, refusals that
// repair, spilled results behind handles, and per-turn loop guards.

#include "lol/config/scrub.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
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
    Tool tool; // holds the manager by reference only, so it may be made before the start

    explicit Gate(std::vector<ServerConfig> servers, Tier tier = Tier::main)
        : tool(gateway_tool(m, tier)) {
        m.reconcile(std::move(servers));
        REQUIRE(lol::test::run_until(h.io, [this] { return m.settled(); }));
    }

    Gate(const Gate&) = delete;
    Gate& operator=(const Gate&) = delete;
    Gate(Gate&&) = delete;
    Gate& operator=(Gate&&) = delete;

    ~Gate() { lol::test::run(h.io, m.shutdown()); }

    // An empty action is left out.
    ToolResult call(std::string_view action, json::object args) {
        if (!action.empty()) {
            args["action"] = action;
        }
        return h.call(tool, std::move(args));
    }
};

std::string definition(Manager& m, Tier tier) {
    Registry reg;
    REQUIRE(reg.add(gateway_tool(m, tier)));
    return json::serialize(reg.definitions());
}

} // namespace

TEST_CASE("mcp gateway: refusals say how to repair the call", "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")});
    auto r = g.call("call", {{"server", "fake"}, {"tool", "<tool_name>"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "copy a name from `mcp {}`"));
    r = g.call("call", {{"server", "fake"}, {"tool", "read"}});
    CHECK(r.content == "`read` is a lol tool: call it directly");
    r = g.call("call", {{"server", "fake"}, {"tool", "fake.echo"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "no tool `fake.echo` on `fake`"));
    CHECK(has(r.content, "put the server in `server` and the tool in `tool`"));
    r = g.call("call", {{"server", "fake"}, {"tool", "nope"}});
    CHECK(r.content == "no tool `nope` on `fake`; `mcp {server: \"fake\"}` lists them");
    r = g.call("call", {{"server", "fake"}, {"tool", "ecoh"}}); // a typo: the near name is offered
    CHECK(r.content ==
          "no tool `ecoh` on `fake`; did you mean `echo`; `mcp {server: \"fake\"}` lists them");
    r = g.call("call", {{"server", "jira"}, {"tool", "echo"}});
    CHECK(has(r.content, "no MCP server `jira`; servers: fake"));
    r = g.call("call", {{"server", "fake"}, {"tool", "echo"}, {"args", "text"}});
    CHECK(has(r.content, "args must be an object"));
    r = g.call("describe", {{"server", "fake"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "describe needs server and tool"));
    // Its own tool may act, so a call is never guessed.
    r = g.call({}, {{"server", "fake"}, {"tool", "echo"}});
    CHECK(r.is_error);
    CHECK(has(r.content, "action call runs it, describe shows its input schema"));
    r = g.call("run", {{"server", "fake"}, {"tool", "echo"}});
    CHECK(r.content == "mcp: unknown action `run`: one of list, describe, call, fetch");
}

TEST_CASE("mcp gateway: no server is dialled until a gateway call needs it",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    const lol::test::TempDir notes_dir;
    const auto notes = notes_dir.path() / "notes.jsonl";
    Gate g({fake_stdio("fake", {{"FAKE_MCP_NOTES", notes.string()}})});
    CHECK_FALSE(std::filesystem::exists(notes)); // never initialized: never spawned
    const auto r = g.call("list", {});
    CHECK_FALSE(r.is_error);
    CHECK(std::filesystem::exists(notes)); // notifications/initialized arrived
}

TEST_CASE("mcp gateway: its definition does not move with what is connected",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager empty(h.io.get_executor(), fast_options(), nullptr, nullptr);
    const auto none = definition(empty, Tier::main);

    Gate g({fake_stdio("one"),
            fake_stdio("two", {{"FAKE_MCP_EXTRA", "40"}}),
            fake_stdio("three", {{"FAKE_MCP_EXTRA", "100"}})});
    REQUIRE_FALSE(g.call("list", {}).is_error); // every server connected and listed
    CHECK(definition(g.m, Tier::main) == none);
    CHECK(definition(g.m, Tier::read_only) == none);
}

TEST_CASE("mcp gateway: {} lists every server; a filter miss names what is connected",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake"), fake_stdio("Other-Server", {{"FAKE_MCP_EXTRA", "2"}})});
    const auto miss = g.call("list", {{"query", "zzz"}});
    CHECK_FALSE(miss.is_error);
    CHECK(miss.content ==
          "no tool matches `zzz`; connected: fake (8 tools), other_server (10 tools)");

    const auto all = g.call({}, {});
    CHECK(has(all.content, "fake (ready, 8 tools)\n"));
    CHECK(has(all.content, "other_server (ready, 10 tools)\n"));
    CHECK(has(all.content, "  echo — Echo the arguments back. ()\n"));
    CHECK(has(all.content, "  t1 — Generated tool 1. ()\n"));

    const auto one = g.call("list", {{"server", "other-server"}, {"query", "t"}});
    CHECK_FALSE(has(one.content, "fake ("));
    CHECK(has(one.content, "other_server (ready, 10 tools)"));

    const auto capped = g.call("list", {{"limit", 3}});
    CHECK(has(capped.content, "… 15 more; narrow with query or server"));
    CHECK(g.call("list", {{"limit", 0}}).is_error);
}

TEST_CASE("mcp gateway: describe gives one schema; call uses the listed ids verbatim",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")});
    const auto d = g.call("describe", {{"server", "fake"}, {"tool", "echo"}});
    CHECK(has(d.content, "fake · echo\nEcho the arguments back.\nSecond line.\ninput schema: {"));
    const auto none = g.call("describe", {{"server", "fake"}, {"tool", "nope"}});
    CHECK(none.is_error);
    CHECK(has(none.content, "no tool `nope` on `fake`"));

    const auto r =
        g.call("call", {{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", "hi"}}}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "[mcp fake · echo]\n{\"text\": \"hi\"}");
    const auto failed = g.call("call", {{"server", "fake"}, {"tool", "fail"}});
    CHECK(failed.is_error);
    CHECK(failed.content == "[mcp fake · fail]\nit broke");
}

TEST_CASE("mcp gateway: no page of a large result holds a part of a key",
          "[tools][mcp][concurrency][cut]") {
    // Failure first: a page ended in the middle of a key, and the next one began there.
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    using lol::test::holds_cut_key;
    const std::vector<std::string> keys{std::string(lol::test::kFakeKey)};
    const lol::config::Scrubber scrubber{keys};
    Gate g({fake_stdio("fake")});
    g.h.services.scrubber = [&scrubber] { return &scrubber; };
    int kept = 0;
    for (const std::size_t at : {0UZ, 4UZ, 8UZ, 12UZ}) {
        CAPTURE(at);
        const auto text = lol::test::keys_from(at, 110UZ * 1024);
        const auto big =
            g.call("call", {{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", text}}}});
        CHECK(has(big.content, "\npreview:\n"));
        CHECK_FALSE(holds_cut_key(big.content));
        const auto handle = std::format("r{}", ++kept);
        std::string all;
        for (const int chunk : {1, 2, 3}) {
            const auto page = g.call("fetch", {{"handle", handle}, {"chunk", chunk}}).content;
            CHECK_FALSE(holds_cut_key(page));
            all += page.substr(page.find('\n') + 1);
        }
        CHECK(all == std::format("{{\"text\": \"{}\"}}", text)); // nothing twice, nothing left out
        const auto value = g.call("fetch", {{"handle", handle}, {"path", "text"}}).content;
        CHECK(has(value, "… cut at 48 KB"));
        CHECK_FALSE(holds_cut_key(value));
    }
}

TEST_CASE("mcp gateway: a page ends in front of a key longer than any private key",
          "[tools][mcp][concurrency][cut]") {
    // Failure first: 16 KB behind the page's end were looked at, and a key of 20 KB was none there.
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    const std::vector<std::string> keys{lol::test::long_key()};
    const lol::config::Scrubber scrubber{keys};
    Gate g({fake_stdio("fake")});
    g.h.services.scrubber = [&scrubber] { return &scrubber; };
    const auto text = std::string((48UZ * 1024) - 100, '.') + lol::test::long_key() +
                      std::string(48UZ * 1024, '.');
    (void)g.call("call", {{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", text}}}});
    for (const int chunk : {1, 2, 3}) {
        CAPTURE(chunk);
        const auto page = g.call("fetch", {{"handle", "r1"}, {"chunk", chunk}});
        CHECK_FALSE(page.is_error);
        CHECK_FALSE(lol::test::holds_edge_of_long_key(scrubber.scrub(page.content)));
    }
}

TEST_CASE("mcp gateway: pages of a result with secrets on their edges stay under the cap",
          "[tools][mcp][concurrency][cut]") {
    // Failure first: a page whose end moved behind its 48 KB did not end sooner for that, so it was
    // over the executor's cap and saved once more; and one began at a signature, without its name.
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    constexpr std::size_t kPage = 48UZ * 1024;
    const std::string pem = std::format(
        "{}\n{}-----END PRIVATE KEY-----\n", lol::test::kPemBegin, lol::test::pem_body(9000));
    const std::string url =
        std::format("https://b.example/x?X-Amz-Signature={}&y=1 ", std::string(64, 'a'));
    const auto kept = [](std::string_view text) { // as json.dumps writes it
        return json::serialize(json::value(text));
    };
    const auto secret = GENERATE_COPY(std::string(pem), std::string(url));
    Gate g({fake_stdio("fake")});
    int handles = 0;
    for (const std::size_t before : {secret.size() - 1, secret.size() / 2, 40UZ, 25UZ, 1UZ}) {
        CAPTURE(before);
        // One on the edge of each page, and nothing else: each edge moves the ones behind it.
        std::string text;
        for (int i = 1; i <= 3; ++i) {
            text +=
                std::string((kPage * static_cast<std::size_t>(i)) - before - 12 - text.size(), '.');
            text += secret;
        }
        text += std::string(kPage, '.');
        (void)g.call("call", {{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", text}}}});
        const auto handle = std::format("r{}", ++handles);
        std::string all;
        for (int chunk = 1, chunks = 1; chunk <= chunks; ++chunk) {
            CAPTURE(chunk, chunks);
            const auto page = g.call("fetch", {{"handle", handle}, {"chunk", chunk}});
            REQUIRE_FALSE(page.is_error);
            const auto head = page.content.substr(0, page.content.find('\n'));
            chunks = std::stoi(head.substr(head.rfind(' ') + 1));
            const auto shown = page.content.substr(head.size() + 1);
            CHECK(shown.size() <= kPage);
            CHECK(page.content.size() <= kResultCapBytes);
            // Whoever scrubs the page by itself finds all of it.
            const auto clean = lol::config::Scrubber{{}}.scrub(shown);
            CHECK_FALSE(lol::test::holds_part_of_pem(clean));
            CHECK_FALSE(clean.contains("aaaaaaaa"));
            all += shown;
        }
        CHECK(all ==
              std::format("{{\"text\": {}}}", kept(text))); // nothing twice, nothing left out
        const auto past = g.call("fetch", {{"handle", handle}, {"chunk", 9}});
        CHECK(past.is_error);
        CHECK(has(past.content, "chunks of 48 KB (1–"));
    }
}

TEST_CASE("mcp gateway: a large result is kept under a handle and paged",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake", {{"FAKE_MCP_ROWS", "1"}})});
    auto missing = g.call("fetch", {{"handle", "r9"}});
    CHECK(missing.content == "no handle `r9`; handles this session: none yet");

    const auto big = g.call("call", {{"server", "fake"}, {"tool", "big"}});
    CHECK_FALSE(big.is_error);
    CHECK(big.content.size() < 4 * 1024);
    CHECK(has(big.content, "result kept as r1 (80000 bytes): text, 1 lines"));
    auto page = g.call({}, {{"handle", "r1"}, {"chunk", 2}}); // a handle alone says fetch
    CHECK(page.content.starts_with("r1 · chunk 2 of 2\nxxx"));
    CHECK(g.call("fetch", {{"handle", "r1"}, {"chunk", 3}}).content ==
          "chunk 3: r1 has 2 chunks of 48 KB (1–2)");
    CHECK(has(g.call("fetch", {{"handle", "r1"}, {"path", "a"}}).content, "r1 is text, not JSON"));

    const auto rows =
        g.call("call", {{"server", "fake"}, {"tool", "rows"}, {"args", {{"count", 2000}}}});
    CHECK(has(rows.content, "result kept as r2"));
    CHECK(has(rows.content, "JSON array of 2000; element fields: id, kind, name"));
    page = g.call("fetch",
                  {{"handle", "r2"},
                   {"where", {{"kind", "odd"}}},
                   {"fields", json::array{"id"}},
                   {"offset", 1},
                   {"limit", 2}});
    CHECK(page.content == "r2 · elements 1–3 of 1000\n[{\"id\":3},{\"id\":5}]");
    page = g.call("fetch", {{"handle", "r2"}, {"path", "7.name"}});
    CHECK(page.content == "r2 · 7.name\n\"row 7\"");
    page = g.call("fetch", {{"handle", "r2"}, {"path", "7.nope"}});
    CHECK(page.is_error);
    CHECK(page.content == "path: no key `nope` at `7`; keys: id, kind, name");
    missing = g.call("fetch", {{"handle", "r9"}});
    CHECK(missing.content == "no handle `r9`; handles this session: r1, r2");
}

TEST_CASE("mcp gateway: a page stays under the executor's cap and holds whole elements only",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake", {{"FAKE_MCP_ROWS", "1"}})});
    REQUIRE(has(g.call("call", {{"server", "fake"}, {"tool", "big"}}).content, "r1"));
    REQUIRE(has(
        g.call("call", {{"server", "fake"}, {"tool", "rows"}, {"args", {{"count", 2000}}}}).content,
        "r2"));
    // The executor saves anything over its cap to a file: a page must stay under it.
    CHECK(g.call("fetch", {{"handle", "r1"}}).content.size() <= kResultCapBytes);

    std::int64_t next = 0;
    int pages = 0;
    while (next < 2000) {
        const auto page = g.call("fetch", {{"handle", "r2"}, {"offset", next}});
        REQUIRE_FALSE(page.is_error);
        REQUIRE(page.content.size() <= kResultCapBytes);
        const auto open = page.content.find("\n[");
        const auto close = page.content.find(']', open);
        const auto rows = json::parse(page.content.substr(open + 1, close - open));
        REQUIRE_FALSE(rows.as_array().empty());
        CHECK(rows.as_array().front().at("id").as_int64() == next);
        next += std::ssize(rows.as_array()); // no element is skipped or repeated
        CHECK(has(page.content, std::format("next: offset {}", next)) == (next < 2000));
        ++pages;
    }
    CHECK(pages > 1);

    REQUIRE(has(
        g.call("call",
               {{"server", "fake"}, {"tool", "rows"}, {"args", {{"count", 1}, {"pad", 60'000}}}})
            .content,
        "r3"));
    const auto wide = g.call("fetch", {{"handle", "r3"}, {"limit", 1}});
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
    CHECK(g.call("call", read).content == "[mcp server_id · read]\n{}");
    CHECK(has(g.call("describe", read).content, "server_id · read\nNamed by the test."));
}

TEST_CASE("mcp gateway: repeated calls and pages are warned, then refused, per turn",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")});
    const json::object same{{"server", "fake"}, {"tool", "echo"}, {"args", {{"text", "a"}}}};
    CHECK_FALSE(has(g.call("call", same).content, "note:"));
    CHECK_FALSE(has(g.call("call", same).content, "note:"));
    CHECK(has(g.call("call", same).content, "note: this exact call ran 3 times this turn"));
    CHECK_FALSE(g.call("call", same).is_error);
    const auto refused = g.call("call", same);
    CHECK(refused.is_error);
    CHECK(has(refused.content, "already ran 4 times this turn"));
    ++g.h.agent.turn; // the next user message: counts start over
    CHECK_FALSE(g.call("call", same).is_error);

    REQUIRE(has(g.call("call", {{"server", "fake"}, {"tool", "big"}}).content, "r1"));
    for (int i = 1; i <= 20; ++i) {
        REQUIRE_FALSE(has(g.call("fetch", {{"handle", "r1"}}).content, "note:"));
    }
    for (int i = 21; i <= 40; ++i) {
        REQUIRE(has(g.call("fetch", {{"handle", "r1"}}).content, "note:"));
    }
    CHECK(g.call("fetch", {{"handle", "r1"}}).is_error);
}

TEST_CASE("mcp gateway: a read-only agent runs only readOnlyHint tools",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Gate g({fake_stdio("fake")}, Tier::read_only);
    const auto refused = g.call("call", {{"server", "fake"}, {"tool", "fail"}});
    CHECK(refused.is_error);
    CHECK(has(refused.content, "not marked read-only (readOnlyHint)"));
    CHECK(has(refused.content, "report it to the main agent"));
    CHECK_FALSE(g.call("call", {{"server", "fake"}, {"tool", "echo"}}).is_error);
    const auto list = g.call("list", {});
    CHECK(has(list.content, "  slow — Sleep for `seconds`. () · not read-only: main only\n"));
    CHECK(has(list.content, "  echo — Echo the arguments back. ()\n"));
}
