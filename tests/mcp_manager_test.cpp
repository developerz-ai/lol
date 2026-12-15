#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/mcp/names.hpp"
#include "lol/tools/process.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <sstream>
#include <thread>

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

bool has_line(const std::vector<std::string>& lines, std::string_view needle) {
    return std::ranges::any_of(
        lines, [needle](const std::string& l) { return l.find(needle) != std::string::npos; });
}

std::string quote_json(const std::filesystem::path& p) {
    return json::serialize(json::value(p.string()));
}

std::string mcp_json(std::string_view servers_body) {
    return std::format(R"({{"mcpServers": {{{}}}}})", servers_body);
}

std::string stdio_entry(std::string_view name, std::string_view env = "{}") {
    return std::format(R"("{}": {{"command": {}, "args": [{}], "env": {}}})",
                       name,
                       quote_json(lol::test::python3()),
                       quote_json(lol::test::mcp_fixture("fake_server.py")),
                       env);
}

} // namespace

TEST_CASE("mcp manager: a down server is named with its reason, never absent",
          "[tools][mcp][concurrency]") {
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    ServerConfig missing;
    missing.name = "gh";
    missing.command = "gh-mcp";
    missing.skip_reason = "missing env GH_TOKEN (fix: export GH_TOKEN=…)";
    ServerConfig broken;
    broken.name = "broken";
    broken.command = "lol-no-such-mcp-server";
    ServerConfig remote;
    remote.name = "remote";
    remote.kind = Kind::http;
    remote.url = "https://x.test/mcp";
    m.start({missing, broken, remote});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto st = m.status();
    CHECK(has_line(st, "gh: down: missing env GH_TOKEN"));
    CHECK(has_line(st, "broken: down: lol-no-such-mcp-server: command not found"));
    CHECK(has_line(st, "remote: down: no HTTP client"));

    Registry reg;
    m.sync(reg);
    CHECK(reg.all().empty());
}

TEST_CASE("mcp manager: cached tools are served before the server answers",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    lol::test::FakeCache cache;
    auto cfg = fake_stdio("fake", {{"FAKE_MCP_DELAY", "1"}});
    cache.put(
        config_hash(cfg),
        R"([{"name":"cached_tool","description":"from the cache","inputSchema":{"type":"object"}}])");
    Manager m(h.io.get_executor(), fast_options(), &cache, nullptr);
    m.start({cfg});
    h.io.restart();
    h.io.run_for(50ms); // the reconcile ran; the handshake is still waiting on the 1 s delay
    Registry reg;
    m.sync(reg);
    CHECK(reg.find("mcp__fake__cached_tool") != nullptr);
    CHECK(has_line(m.status(), "fake: connecting (1 cached tools)"));

    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    m.sync(reg);
    CHECK(reg.find("mcp__fake__cached_tool") == nullptr);
    CHECK(reg.find("mcp__fake__echo") != nullptr);
    CHECK(has_line(m.status(), "fake: 8 tools"));
    CHECK(cache.entries.at(config_hash(cfg)).find("\"echo\"") != std::string::npos); // refreshed
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: calls go through the registry; results bound; list_changed at sync",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.start({fake_stdio("fake")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    Registry reg;
    m.sync(reg);
    const auto* echo = reg.find("mcp__fake__echo");
    REQUIRE(echo != nullptr);
    CHECK(echo->description.starts_with("Echo the arguments back."));

    const auto r = h.call(*echo, json::object{{"text", "yo"}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == R"({"text": "yo"})");

    const auto big = h.call(*reg.find("mcp__fake__big"), {});
    CHECK(big.content.size() < 10 * 1024);
    CHECK(big.content.find("full result: ") != std::string::npos);
    CHECK(big.content.find("narrow the query") != std::string::npos); // read-only tool

    const auto failed = h.call(*reg.find("mcp__fake__fail"), {});
    CHECK(failed.is_error);

    REQUIRE_FALSE(h.call(*reg.find("mcp__fake__trigger_change"), {}).is_error);
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(reg.find("mcp__fake__added") == nullptr); // not mid-turn
    m.sync(reg);
    CHECK(reg.find("mcp__fake__added") != nullptr);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: many tools are deferred; the schema comes on first use",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.start({fake_stdio("fake", {{"FAKE_MCP_EXTRA", "30"}})});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    Registry reg;
    m.sync(reg);
    CHECK(m.deferred());
    const auto* echo = reg.find("mcp__fake__echo");
    REQUIRE(echo != nullptr);
    CHECK(echo->description == "Echo the arguments back."); // one line
    CHECK(echo->schema == json::object{{"type", "object"}});
    CHECK(lol::test::must(m.full_schema("mcp__fake__echo")).contains("properties"));

    const auto first = h.call(*echo, json::object{{"text", "a"}});
    CHECK(first.is_error);
    CHECK(first.content.find("full input schema") != std::string::npos);
    const auto second = h.call(*echo, json::object{{"text", "a"}});
    CHECK_FALSE(second.is_error);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: .mcp.json edits add, change and remove servers while connected",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    const auto file = put(h.dir, ".mcp.json", mcp_json(stdio_entry("one")));
    ConfigWatch watch({file});
    const auto env = process_env();

    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_line(m.status(), "one: 8 tools"));
    CHECK_FALSE(m.reload_if_changed(watch, env)); // nothing changed: no work

    std::this_thread::sleep_for(5ms);
    put(h.dir,
        ".mcp.json",
        mcp_json(stdio_entry("one") + "," + stdio_entry("two", R"({"FAKE_MCP_EXTRA": "1"})")));
    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_line(m.status(), "one: 8 tools"));
    CHECK(has_line(m.status(), "two: 9 tools"));

    std::this_thread::sleep_for(5ms);
    put(h.dir, ".mcp.json", mcp_json(stdio_entry("two", R"({"FAKE_MCP_EXTRA": "2"})")));
    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto st = m.status();
    CHECK_FALSE(has_line(st, "one:"));
    CHECK(has_line(st, "two: 10 tools")); // restarted with the changed env
    Registry reg;
    m.sync(reg);
    CHECK(reg.find("mcp__one__echo") == nullptr);
    CHECK(reg.find("mcp__two__t1") != nullptr);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a reload never makes a new server wait for old servers to exit",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    auto o = fast_options();
    o.stdio = {.exit_wait = 1500ms, .kill_grace = 1500ms}; // each old server takes >= 1.5 s
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    const auto file = put(h.dir,
                          ".mcp.json",
                          mcp_json(stdio_entry("a", R"({"FAKE_MCP_IGNORE_EOF": "1"})") + "," +
                                   stdio_entry("b", R"({"FAKE_MCP_IGNORE_EOF": "1"})")));
    ConfigWatch watch({file});
    const auto env = process_env();
    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));

    std::this_thread::sleep_for(5ms);
    put(h.dir, ".mcp.json", mcp_json(stdio_entry("c")));
    const auto t0 = std::chrono::steady_clock::now();
    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "c: 8 tools"); }));
    // Serial closes would hold c back for both exit windows (3 s+); it waits for neither.
    CHECK(std::chrono::steady_clock::now() - t0 < 1400ms);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a dead server reconnects lazily on the next call",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.start({fake_stdio("fake")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    Registry reg;
    m.sync(reg);
    const auto who = h.call(*reg.find("mcp__fake__whoami"), {});
    std::istringstream ids(who.content);
    pid_t pid = 0;
    ids >> pid;
    REQUIRE(pid > 0);
    ::kill(pid, SIGKILL);

    // The call that finds it dead reports it (never retried), the server goes down...
    const auto dead = h.call(*reg.find("mcp__fake__echo"), {});
    CHECK(dead.is_error);
    CHECK(has_line(m.status(), "fake: down"));
    // ...and after the backoff the next call reconnects and works.
    std::this_thread::sleep_for(100ms);
    const auto back = h.call(*reg.find("mcp__fake__echo"), json::object{{"text", "again"}});
    CHECK_FALSE(back.is_error);
    CHECK(has_line(m.status(), "fake: 8 tools"));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: destruction leaves no server process behind", "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    pid_t pgid = 0;
    {
        lol::test::ToolHarness h;
        Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
        m.start({fake_stdio("fake", {{"FAKE_MCP_IGNORE_EOF", "1"}})});
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        Registry reg;
        m.sync(reg);
        REQUIRE_FALSE(h.call(*reg.find("mcp__fake__spawn_child"), {}).is_error);
        std::istringstream ids(h.call(*reg.find("mcp__fake__whoami"), {}).content);
        pid_t pid = 0;
        ids >> pid >> pgid;
        REQUIRE(pgid > 0);
        CHECK(lol::tools::group_members(pgid).size() >= 2);
    } // ~Manager runs the blocking ladder; ~ToolHarness destroys the io_context
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!lol::tools::group_members(pgid).empty() &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(20ms);
    }
    CHECK(lol::tools::group_members(pgid).empty());
    CHECK(lol::tools::zombie_children().empty());
}

namespace {

// Every server process a manager started, in order.
struct Spawned {
    std::vector<pid_t> pids;

    void watch(ManagerOptions& o) {
        o.stdio.hooks.on_spawn = [this](pid_t pgid, std::string_view /*cmd*/) {
            pids.push_back(pgid);
            return std::uint64_t{0};
        };
    }
};

bool group_gone(pid_t pgid) {
    return group_members(pgid).empty();
}

// A server that outlives its stdin: closing it takes the whole exit window, then the kill ladder.
// It offers 8 tools plus `extra`.
ServerConfig stubborn(std::string_view revision, std::string extra = "0") {
    return fake_stdio("s",
                      {{"FAKE_MCP_IGNORE_EOF", "1"},
                       {"FAKE_MCP_EXTRA", std::move(extra)},
                       {"REVISION", std::string(revision)}});
}

} // namespace

TEST_CASE("mcp manager: a third config waits for the first server to be gone too",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Spawned spawned;
    auto o = fast_options();
    o.stdio = {.exit_wait = 1000ms, .kill_grace = 300ms, .hooks = {}};
    spawned.watch(o);
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.start({stubborn("1")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "s: 8 tools"); }));
    REQUIRE(spawned.pids.size() == 1);
    const auto first = spawned.pids[0];
    m.reconcile({stubborn("2")}); // waits for the first to release its port or lock
    h.io.restart();
    h.io.run_for(100ms);
    REQUIRE_FALSE(group_gone(first));
    m.reconcile({stubborn("3", "1")}); // replaces the waiting second
    REQUIRE(lol::test::run_until(h.io, [&spawned] { return spawned.pids.size() >= 2; }));
    CHECK(group_gone(first)); // nothing else may start while it lives
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_line(m.status(), "s: 9 tools")); // the third's list
    CHECK(spawned.pids.size() == 2);           // the second was out of date before it could start
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a replacement removed while it waits never starts",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Spawned spawned;
    auto o = fast_options();
    o.stdio = {.exit_wait = 1000ms, .kill_grace = 300ms, .hooks = {}};
    spawned.watch(o);
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.start({stubborn("1")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "s: 8 tools"); }));
    m.reconcile({stubborn("2")});
    h.io.restart();
    h.io.run_for(100ms);
    m.reconcile({});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(spawned.pids.size() == 1);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a replacement dropped while it waits and then restored does start",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Spawned spawned;
    auto o = fast_options();
    o.stdio = {.exit_wait = 2000ms, .kill_grace = 300ms, .hooks = {}};
    spawned.watch(o);
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    const auto quick = [](std::string extra) { // gone 0.5 s after its stdin closes
        return fake_stdio("q",
                          {{"FAKE_MCP_EXIT_DELAY", "0.5"}, {"FAKE_MCP_EXTRA", std::move(extra)}});
    };
    m.start({stubborn("1")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    m.reconcile({quick("0"), stubborn("1")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "q: 8 tools"); }));
    REQUIRE(spawned.pids.size() == 2);
    m.reconcile({quick("1"), stubborn("2")});
    h.io.restart();
    h.io.run_for(100ms);
    m.reconcile({stubborn("2")});
    REQUIRE_FALSE(group_gone(spawned.pids[1])); // dropped while its replacement still waits
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "q: down"); }));
    m.reconcile({quick("1"), stubborn("2")});
    REQUIRE_FALSE(group_gone(spawned.pids[0])); // restored before the manager read the drop
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_line(m.status(), "q: 9 tools"));
    CHECK(has_line(m.status(), "s: 8 tools"));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a server removed and added back waits for its old process",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Spawned spawned;
    auto o = fast_options();
    o.stdio = {.exit_wait = 1000ms, .kill_grace = 300ms, .hooks = {}};
    spawned.watch(o);
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.start({stubborn("1")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "s: 8 tools"); }));
    const auto first = spawned.pids.at(0);
    m.reconcile({});
    h.io.restart();
    h.io.run_for(100ms);
    m.reconcile({stubborn("1")});
    REQUIRE(lol::test::run_until(h.io, [&spawned] { return spawned.pids.size() >= 2; }));
    CHECK(group_gone(first));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: shutdown waits for servers a reload is still closing",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Spawned spawned;
    auto o = fast_options();
    o.stdio = {.exit_wait = 1000ms, .kill_grace = 300ms, .hooks = {}};
    spawned.watch(o);
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.start({stubborn("1")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "s: 8 tools"); }));
    m.reconcile({});
    h.io.restart();
    h.io.run_for(100ms);
    REQUIRE_FALSE(group_gone(spawned.pids.at(0)));
    lol::test::run(h.io, m.shutdown());
    CHECK(group_gone(spawned.pids.at(0)));
}

TEST_CASE("mcp manager: shutdown waits for a server whose handshake just failed",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Spawned spawned;
    auto o = fast_options();
    o.connect_deadline = 400ms;
    o.cold_tries = 1;
    o.stdio = {.exit_wait = 1000ms, .kill_grace = 300ms, .hooks = {}};
    spawned.watch(o);
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.start({fake_stdio("s", {{"FAKE_MCP_SILENT", "1"}, {"FAKE_MCP_IGNORE_EOF", "1"}})});
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "s: down"); }));
    REQUIRE_FALSE(group_gone(spawned.pids.at(0)));
    lol::test::run(h.io, m.shutdown());
    CHECK(group_gone(spawned.pids.at(0)));
}

TEST_CASE("mcp manager: destruction kills servers a reload is still closing",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    Spawned spawned;
    auto h = std::make_unique<lol::test::ToolHarness>();
    {
        auto o = fast_options();
        o.stdio = {.exit_wait = 5000ms, .kill_grace = 300ms, .hooks = {}};
        spawned.watch(o);
        Manager m(h->io.get_executor(), o, nullptr, nullptr);
        m.start({stubborn("1")});
        REQUIRE(lol::test::run_until(h->io, [&m] { return has_line(m.status(), "s: 8 tools"); }));
        m.reconcile({});
        h->io.restart();
        h->io.run_for(100ms);
        REQUIRE_FALSE(group_gone(spawned.pids.at(0)));
    }
    CHECK(group_gone(spawned.pids.at(0))); // the manager owned it
    h.reset();
    CHECK(group_gone(spawned.pids.at(0))); // and nothing is left once its io_context is gone
}
