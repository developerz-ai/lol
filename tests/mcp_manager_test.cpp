#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/process.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"
#include <sys/resource.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <csignal>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <thread>
#include <utility>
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

// The text of a tools/call result, the way the gateway shows it.
std::string text_of(const std::expected<json::value, std::string>& r) {
    REQUIRE(r);
    return convert_result(*r).content;
}

Manager::Listed listed_one(lol::test::ToolHarness& h, Manager& m, std::string id) {
    auto all = lol::test::run(h.io, m.list({std::move(id)}));
    REQUIRE(all.size() == 1);
    return all.front();
}

bool has_tool(const Manager::Listed& l, std::string_view name) {
    return std::ranges::any_of(l.tools, [name](const ToolDef& t) { return t.name == name; });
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
    m.reconcile({missing, broken, remote});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    // lazy: nothing was dialled, only the unconfigurable server is down already
    auto st = m.status();
    CHECK(has_line(st, "gh: down: missing env GH_TOKEN"));
    CHECK(has_line(st, "broken: not connected"));
    CHECK(has_line(st, "remote: not connected"));

    const auto listed = lol::test::run(h.io, m.list({}));
    REQUIRE(listed.size() == 3);
    st = m.status();
    CHECK(has_line(st, "broken: down: lol-no-such-mcp-server: command not found"));
    CHECK(has_line(st, "remote: down: no HTTP client"));
    for (const auto& l : listed) {
        CHECK(l.tools.empty());
        CHECK(l.state.starts_with("down: "));
    }
}

TEST_CASE("mcp manager: nothing connects until a list or call needs it",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    lol::test::FakeCache cache;
    auto cfg = fake_stdio("fake");
    cache.put(
        config_hash(cfg),
        R"([{"name":"cached_tool","description":"from the cache","inputSchema":{"type":"object"}}])");
    Manager m(h.io.get_executor(), fast_options(), &cache, nullptr);
    m.reconcile({cfg});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_line(m.status(), "fake: not connected (1 cached tools)"));
    CHECK(lol::tools::zombie_children().empty());

    const auto live = listed_one(h, m, "fake");
    CHECK(live.state == "ready");
    CHECK(has_tool(live, "echo"));
    CHECK_FALSE(has_tool(live, "cached_tool"));
    CHECK(has_line(m.status(), "fake: 8 tools"));
    CHECK(cache.entries.at(config_hash(cfg)).find("\"echo\"") != std::string::npos); // refreshed
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: ids are slugs; a slug two names share is told apart", "[tools][mcp]") {
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    ServerConfig a;
    a.name = "My-Server";
    a.skip_reason = "off";
    ServerConfig b = a;
    b.name = "my_server";
    m.reconcile({a, b});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto refs = m.servers();
    REQUIRE(refs.size() == 2);
    CHECK(refs[0].id == "my_server");
    CHECK(refs[0].label == "My-Server");
    CHECK(refs[1].id == "my_server_2");
    CHECK(refs[1].label == "my_server");

    // The other server leaves: its id is not handed to the one that stays.
    m.reconcile({b});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    REQUIRE(m.servers().size() == 1);
    CHECK(m.servers()[0].id == "my_server_2");
}

TEST_CASE("mcp manager: calls are forwarded once; list_changed refreshes the list",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.reconcile({fake_stdio("fake")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(text_of(lol::test::run(h.io, m.call("fake", "echo", json::object{{"text", "yo"}}))) ==
          R"({"text": "yo"})");

    const auto failed = lol::test::run(h.io, m.call("fake", "fail", {}));
    REQUIRE(failed);
    CHECK(convert_result(*failed).is_error);
    CHECK_FALSE(lol::test::run(h.io, m.call("nope", "echo", {})));

    REQUIRE(lol::test::run(h.io, m.call("fake", "trigger_change", {})));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_tool(listed_one(h, m, "fake"), "added"));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: list_changed refreshes at most one list a second",
          "[tools][mcp][concurrency]") {
    // Two announcements less than a second apart each listed at once when the first list had
    // finished before the second came: the gap held only while a refresh was still running.
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    const auto lists = h.dir / "lists.txt";
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.reconcile({fake_stdio("fake", {{"FAKE_MCP_LISTS", lists.string()}})});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    REQUIRE(lol::test::run(h.io, m.call("fake", "trigger_change", {})));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    REQUIRE(lol::test::run(h.io, m.call("fake", "trigger_change", {})));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    std::vector<double> at;
    std::ifstream in(lists);
    for (double t = 0; in >> t;) {
        at.push_back(t);
    }
    REQUIRE(at.size() == 3); // the connect, then one list per announcement
    CHECK(at[2] - at[1] >= 0.9);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: handles keep results for the session", "[tools][mcp]") {
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    const auto dir = h.dir / "mcp";
    CHECK_FALSE(m.kept_size("r1"));
    CHECK_FALSE(m.keep("/dev/null/nowhere", "x")); // an unwritable place is an error
    CHECK(m.handles().empty());
    CHECK(m.keep(dir, "one") == "r1");
    CHECK(m.keep(dir, "three") == "r2");
    CHECK(m.kept_size("r2") == 5U);
    CHECK(m.read_kept("r2", 0, 99) == "three");
    CHECK(m.read_kept("r2", 2, 2) == "re");
    CHECK(m.read_kept("r2", 9, 2) == "");
    CHECK_FALSE(m.read_kept("r3", 0, 1));
    CHECK_FALSE(m.kept_size("r3"));
    CHECK_FALSE(m.kept_size("x1"));
    CHECK_FALSE(m.kept_size("r"));
    CHECK(std::filesystem::is_empty(dir)); // no file is left to clean up
    CHECK(m.handles() == std::vector<std::string>{"r1", "r2"});
}

TEST_CASE("mcp manager: a result that does not fit on disk leaves nothing behind", "[tools][mcp]") {
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    const auto dir = h.dir / "mcp";
    // A file size limit stands in for a full disk: the write stops part way, then fails.
    // Both go back on every exit: a shard runs many cases in this process.
    std::optional<lol::test::ScopedSignal> no_sigxfsz(std::in_place, SIGXFSZ, SIG_IGN);
    std::optional<lol::test::ScopedRlimit> fsize(std::in_place, RLIMIT_FSIZE, 100);
    REQUIRE((no_sigxfsz->ok() && fsize->ok()));
    const auto too_big = m.keep(dir, std::string(200, 'x'));
    const auto fits = m.keep(dir, "after");
    fsize.reset();
    no_sigxfsz.reset();
    CHECK_FALSE(too_big);
    CHECK(fits == "r1"); // the space of the failed one was given back
    CHECK(m.read_kept("r1", 0, 99) == "after");
}

TEST_CASE("mcp manager: .mcp.json edits add, change and remove servers while connected",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    FileWatch watch({{.path = h.dir / ".mcp.json"}});
    put(h.dir, ".mcp.json", mcp_json(stdio_entry("one")));
    const auto env = process_env();

    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    (void)lol::test::run(h.io, m.list({}));
    CHECK(has_line(m.status(), "one: 8 tools"));
    CHECK_FALSE(m.reload_if_changed(watch, env)); // nothing changed: no work

    put(h.dir,
        ".mcp.json",
        mcp_json(stdio_entry("one") + "," + stdio_entry("two", R"({"FAKE_MCP_EXTRA": "1"})")));
    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    (void)lol::test::run(h.io, m.list({}));
    CHECK(has_line(m.status(), "one: 8 tools"));
    CHECK(has_line(m.status(), "two: 9 tools"));

    put(h.dir, ".mcp.json", mcp_json(stdio_entry("two", R"({"FAKE_MCP_EXTRA": "2"})")));
    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_line(m.status(), "two: not connected")); // the changed server waits for its next use
    const auto two = listed_one(h, m, "two");
    const auto st = m.status();
    CHECK_FALSE(has_line(st, "one:"));
    CHECK(has_line(st, "two: 10 tools")); // restarted with the changed env
    CHECK(has_tool(two, "t1"));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a config saved half way keeps its servers and says where it breaks",
          "[tools][mcp]") {
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    FileWatch watch({{.path = h.dir / ".mcp.json"}, {.path = h.dir / ".lol" / "mcp.json"}});
    put(h.dir,
        ".mcp.json",
        R"({"mcpServers": {"one": {"command": "a"}, "both": {"command": "b"}}})");
    const auto reload = [&] {
        return m.reload_if_changed(watch, process_env()) &&
               lol::test::run_until(h.io, [&m] { return m.settled(); });
    };
    REQUIRE(reload());
    CHECK(m.status() == std::vector<std::string>{"both: not connected", "one: not connected"});

    // The other file changes too: it adds its own, and takes no name from the broken one.
    put(h.dir, ".mcp.json", R"({"mcpServers": {"one": {"command": "a"},)");
    put(h.dir, ".lol/mcp.json", R"({"mcpServers": {"two": {"url": "https://t.example/mcp"},
                                       "both": {"command": "other"}}})");
    REQUIRE(reload());
    const auto st = m.status();
    REQUIRE(st.size() == 4);
    CHECK(st[0] == "both: not connected");
    CHECK(st[1] == "one: not connected");
    CHECK(st[2] == "two: not connected");
    CHECK(st[3].starts_with("config: " + (h.dir / ".mcp.json").string() + ":1:"));
    CHECK(st[3].contains("not JSON"));

    put(h.dir, ".mcp.json", R"({"mcpServers": {}})"); // whole again: what it dropped is gone
    REQUIRE(reload());
    CHECK(m.status() == std::vector<std::string>{"both: not connected", "two: not connected"});
}

TEST_CASE("mcp manager: what a half saved file keeps follows every other rule", "[tools][mcp]") {
    lol::test::ToolHarness h;
    auto o = fast_options();
    o.cwd = h.dir.path();
    lol::test::FakeHttp http;
    Manager m(h.io.get_executor(), o, nullptr, &http);
    FileWatch watch({{.path = h.dir / ".mcp.json"},
                     {.path = h.dir / ".claude/settings.json"},
                     {.path = h.dir / ".cursor/mcp.json"},
                     {.path = h.dir / "home/.claude.json"}});
    const auto reload = [&] {
        return m.reload_if_changed(watch, process_env()) &&
               lol::test::run_until(h.io, [&m] { return m.settled(); });
    };
    const auto state = [&h](std::string_view entry) {
        return R"({"projects": {")" + h.dir.path().string() + R"(": {"mcpServers": {)" +
               std::string(entry) + "}}}}";
    };
    put(h.dir,
        ".mcp.json",
        R"({"mcpServers": {"db": {"command": "team"}, "no": {"command": "n"}}})");
    put(h.dir, "home/.claude.json", state(R"("db": {"command": "/nowhere/mine"})"));
    REQUIRE(reload());
    SECTION("the user's own server for this project still beats the repo's") {
        put(h.dir, "home/.claude.json", R"({"projects": )");
        REQUIRE(reload());
        const auto why = lol::test::run(h.io, m.call("db", "t", {}));
        REQUIRE_FALSE(why);
        CHECK(why.error().contains("/nowhere/mine"));
    }
    SECTION("a server turned down meanwhile goes") {
        put(h.dir, ".mcp.json", R"({"mcpServers": {"db")");
        put(h.dir, ".claude/settings.json", R"({"disabledMcpjsonServers": ["no"]})");
        REQUIRE(reload());
        CHECK_FALSE(has_line(m.status(), "no:"));
        CHECK(has_line(m.status(), "db: not connected"));
    }
    SECTION("what it turned down stays down until it says otherwise") {
        put(h.dir, ".claude/settings.json", R"({"disabledMcpjsonServers": ["no"]})");
        // Read once at the start, as a session does: the first edit is the half saved one.
        std::vector<std::filesystem::path> files;
        for (const auto& w : watch.paths()) {
            files.push_back(w.path);
        }
        m.start(load(files, process_env(), h.dir.path()));
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        REQUIRE_FALSE(has_line(m.status(), "no:"));
        put(h.dir, ".claude/settings.json", R"({"disabledMcpjsonServers": ["no"], "x")");
        REQUIRE(reload());
        CHECK_FALSE(has_line(m.status(), "no:"));
        put(h.dir, ".claude/settings.json", "{}");
        REQUIRE(reload());
        CHECK(has_line(m.status(), "no: not connected"));
    }
    SECTION("headers it borrowed go with the entry they came from") {
        const auto sent = [&] {
            [[maybe_unused]] const auto r = lol::test::run(h.io, m.call("web", "t", {}));
            REQUIRE_FALSE(http.requests.empty());
            return lol::test::header_value(http.requests.back().headers, "A");
        };
        put(h.dir, ".mcp.json", R"({"mcpServers": {"web": {"url": "https://w.example/mcp"}}})");
        put(h.dir,
            ".cursor/mcp.json",
            R"({"mcpServers": {"w": {"url": "https://w.example/mcp", "headers": {"A": "k"}}}})");
        REQUIRE(reload());
        CHECK(sent() == "k");
        put(h.dir, ".mcp.json", R"({"mcpServers": {"web")");
        put(h.dir, ".cursor/mcp.json", "{}");
        REQUIRE(reload());
        CHECK(sent().empty());
    }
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
    FileWatch watch({{.path = h.dir / ".mcp.json"}});
    put(h.dir,
        ".mcp.json",
        mcp_json(stdio_entry("a", R"({"FAKE_MCP_IGNORE_EOF": "1"})") + "," +
                 stdio_entry("b", R"({"FAKE_MCP_IGNORE_EOF": "1"})")));
    const auto env = process_env();
    REQUIRE(m.reload_if_changed(watch, env));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    for (const auto& l : lol::test::run(h.io, m.list({}))) {
        REQUIRE(l.state == "ready"); // running, so the reload has two slow servers to close
    }
    std::vector<pid_t> old;
    for (const auto* id : {"a", "b"}) {
        std::istringstream ids(text_of(lol::test::run(h.io, m.call(id, "whoami", {}))));
        pid_t pid = 0;
        ids >> pid;
        REQUIRE(pid > 0);
        old.push_back(pid);
    }

    put(h.dir, ".mcp.json", mcp_json(stdio_entry("c")));
    REQUIRE(m.reload_if_changed(watch, env));
    // c dials on its first use, which must not queue behind a's and b's exit windows (1.5 s
    // each, they ignore EOF): by order, not a stopwatch, c answers while both still run.
    CHECK(lol::test::run(h.io, m.call("c", "echo", json::object{{"text", "hi"}})));
    for (const auto pid : old) {
        INFO(pid);
        CHECK_FALSE(lol::tools::group_members(pid).empty());
    }
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a changed server starts only after its old process has exited",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    // Each server holds the lock for its whole life and exits at once when another one has it.
    const auto lock = (h.dir / "lock").string();
    m.reconcile({fake_stdio("fake", {{"FAKE_MCP_LOCK", lock}, {"FAKE_MCP_IGNORE_EOF", "1"}})});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    REQUIRE(listed_one(h, m, "fake").state == "ready");

    m.reconcile({fake_stdio("fake", {{"FAKE_MCP_LOCK", lock}, {"FAKE_MCP_EXTRA", "1"}})});
    const auto now = listed_one(h, m, "fake");
    CHECK(now.state == "ready");
    CHECK(has_tool(now, "t0"));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a config replaced while it waits for the old server never starts",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    std::vector<pid_t> spawned;
    auto o = fast_options();
    o.stdio.hooks.on_spawn = [&spawned](pid_t p, std::string_view) {
        spawned.push_back(p);
        return std::uint64_t{1};
    };
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.reconcile({fake_stdio("fake", {{"FAKE_MCP_IGNORE_EOF", "1"}})});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    REQUIRE(listed_one(h, m, "fake").state == "ready");
    REQUIRE(spawned.size() == 1);
    const auto pid = spawned.front();

    m.reconcile({fake_stdio("fake", {{"FAKE_MCP_EXTRA", "2"}})});
    boost::asio::co_spawn(h.io, m.list({}), boost::asio::detached); // dials the second: it waits
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "connecting"); }));
    REQUIRE_FALSE(lol::tools::group_members(pid).empty());
    m.reconcile({fake_stdio("fake", {{"FAKE_MCP_EXTRA", "1"}})});
    CHECK(has_line(m.status(), "fake: connecting")); // the third waits its turn as well
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_tool(listed_one(h, m, "fake"), "t0"));
    CHECK(lol::tools::group_members(pid).empty());
    CHECK(spawned.size() == 2); // the first and the third: the second never ran
    lol::test::run(h.io, m.shutdown());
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

} // namespace

TEST_CASE("mcp manager: a server removed and added back waits for its old process",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Spawned spawned;
    auto o = fast_options();
    spawned.watch(o);
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    const auto server = fake_stdio("s", {{"FAKE_MCP_IGNORE_EOF", "1"}});
    m.reconcile({server});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    REQUIRE(listed_one(h, m, "s").state == "ready");
    m.reconcile({});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.servers().empty(); }));
    m.reconcile({server});
    REQUIRE_FALSE(group_gone(spawned.pids.at(0)));
    REQUIRE(lol::test::run_until(h.io, [&m] { return !m.servers().empty(); }));
    boost::asio::co_spawn(h.io, m.list({}), boost::asio::detached);
    REQUIRE(lol::test::run_until(h.io, [&spawned] { return spawned.pids.size() == 2; }));
    CHECK(group_gone(spawned.pids[0]));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a replacement dropped while it waits never starts, unless restored",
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
    // The slow one keeps the reload open, so the drop is not read when the quick one is gone.
    const auto slow = [](std::string extra) {
        return fake_stdio("s",
                          {{"FAKE_MCP_IGNORE_EOF", "1"}, {"FAKE_MCP_EXTRA", std::move(extra)}});
    };
    const auto quick = [](std::string extra) { // gone 0.5 s after its stdin closes
        return fake_stdio("q",
                          {{"FAKE_MCP_EXIT_DELAY", "0.5"}, {"FAKE_MCP_EXTRA", std::move(extra)}});
    };
    m.reconcile({quick("0"), slow("0")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    REQUIRE(listed_one(h, m, "s").state == "ready");
    REQUIRE(listed_one(h, m, "q").state == "ready");
    REQUIRE(spawned.pids.size() == 2);

    m.reconcile({quick("1"), slow("1")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "q: not connected"); }));
    boost::asio::co_spawn(h.io, m.list({"q"}), boost::asio::detached);
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "q: connecting"); }));
    m.reconcile({slow("1")});
    REQUIRE_FALSE(group_gone(spawned.pids[1])); // dropped while it still waits
    REQUIRE(lol::test::run_until(h.io, [&m] { return !has_line(m.status(), "q: connecting"); }));
    CHECK(spawned.pids.size() == 2);
    SECTION("dropped for good") {
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        CHECK(m.servers().size() == 1);
    }
    SECTION("restored before the drop was read") {
        REQUIRE_FALSE(group_gone(spawned.pids[0]));
        m.reconcile({quick("1"), slow("1")});
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        const auto back = listed_one(h, m, "q");
        CHECK(back.state == "ready");
        CHECK(has_tool(back, "t0"));
    }
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: shutdown and destruction cover a server a reload is still closing",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    std::optional<Manager> m;
    m.emplace(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m->reconcile({fake_stdio("fake", {{"FAKE_MCP_IGNORE_EOF", "1"}})});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m->settled(); }));
    std::istringstream ids(text_of(lol::test::run(h.io, m->call("fake", "whoami", {}))));
    pid_t pid = 0;
    ids >> pid;
    REQUIRE(pid > 0);
    m->reconcile({});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m->servers().empty(); }));
    REQUIRE_FALSE(lol::tools::group_members(pid).empty()); // removed, still closing
    SECTION("shutdown returns once it is gone") {
        lol::test::run(h.io, m->shutdown());
        CHECK(lol::tools::group_members(pid).empty());
    }
    SECTION("the destructor kills it, with nothing left to run the executor") {
        m.reset();
        CHECK(lol::tools::group_members(pid).empty());
    }
}

TEST_CASE("mcp manager: shutdown waits for a server whose handshake just failed",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    pid_t pid = 0;
    auto o = fast_options();
    o.connect_deadline = 200ms;
    o.stdio.hooks.on_spawn = [&pid](pid_t p, std::string_view) {
        pid = p;
        return std::uint64_t{1};
    };
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.reconcile({fake_stdio("fake", {{"FAKE_MCP_SILENT", "1"}, {"FAKE_MCP_IGNORE_EOF", "1"}})});
    boost::asio::co_spawn(h.io, m.list({}), boost::asio::detached);
    REQUIRE(lol::test::run_until(h.io, [&m] { return has_line(m.status(), "fake: down"); }));
    REQUIRE(pid > 0);
    REQUIRE_FALSE(lol::tools::group_members(pid).empty()); // down, still closing
    lol::test::run(h.io, m.shutdown());
    CHECK(lol::tools::group_members(pid).empty());
}

TEST_CASE("mcp manager: two servers on one URL never share a cached list", "[tools][mcp]") {
    ServerConfig a;
    a.name = "work";
    a.kind = Kind::http;
    a.url = "https://mcp.example.test/mcp";
    auto b = a;
    b.name = "home";
    CHECK(config_hash(a) != config_hash(b));
}

TEST_CASE("mcp manager: a read-only call is not sent once the tool loses its read-only mark",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.reconcile({fake_stdio("fake")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(lol::test::run(h.io, m.call("fake", "echo", {}, Tier::read_only)));
    // The server announces a new list, in which echo is no longer read-only.
    REQUIRE(lol::test::run(h.io, m.call("fake", "trigger_change", {})));
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto refused = lol::test::run(h.io, m.call("fake", "echo", {}, Tier::read_only));
    REQUIRE_FALSE(refused);
    CHECK(refused.error() == "not sent: `echo` is no longer marked read-only");
    CHECK(lol::test::run(h.io, m.call("fake", "echo", {}))); // the main agent still may
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a server that died while idle is dialled again by the next call",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.reconcile({fake_stdio("fake")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    std::istringstream ids(text_of(lol::test::run(h.io, m.call("fake", "whoami", {}))));
    pid_t pid = 0;
    ids >> pid;
    REQUIRE(pid > 0);
    ::kill(pid, SIGKILL);
    // It died while idle (the reader sees its end): nothing of the next call was sent yet, so the
    // call dials a new server and goes through, instead of failing once.
    (void)lol::test::run_until(h.io, [] { return false; }, 300ms);
    std::istringstream again(text_of(lol::test::run(h.io, m.call("fake", "whoami", {}))));
    pid_t second = 0;
    again >> second;
    CHECK(second > 0);
    CHECK(second != pid);
    CHECK(has_line(m.status(), "fake: 8 tools"));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE(
    "mcp manager: a server that died in a call while another process has its pipes is dialled "
    "again by the next call",
    "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    // Failure first: the call was over at its deadline, and the next one, too.
    lol::test::ToolHarness h;
    auto options = fast_options();
    options.call_timeout = 60s;
    Manager m(h.io.get_executor(), options, nullptr, nullptr);
    m.reconcile({fake_stdio("fake")});
    const auto t0 = std::chrono::steady_clock::now();
    const auto died =
        lol::test::run(h.io, m.call("fake", "die_held", {{"while", h.dir.path().string()}}));
    REQUIRE_FALSE(died);
    CHECK(died.error().contains("server exited (3)"));
    (void)lol::test::run_until(h.io, [] { return false; }, 300ms); // more than its backoff
    CHECK(text_of(lol::test::run(h.io, m.call("fake", "echo", {{"is", "new"}}))).contains("new"));
    CHECK(std::chrono::steady_clock::now() - t0 < 30s);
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
        m.reconcile({fake_stdio("fake", {{"FAKE_MCP_IGNORE_EOF", "1"}})});
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        REQUIRE(lol::test::run(h.io, m.call("fake", "spawn_child", {})));
        std::istringstream ids(text_of(lol::test::run(h.io, m.call("fake", "whoami", {}))));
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

TEST_CASE("mcp manager: stubborn servers stop side by side, under one deadline",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    // Each ignores its closed stdin and SIGTERM, so each takes its whole time.
    constexpr auto kGrace = 1s;
    std::vector<Clock::time_point> gone;
    std::uint64_t started = 0;
    lol::test::ToolHarness h;
    auto o = fast_options();
    o.stdio = {.exit_wait = 10 * kGrace, .kill_grace = kGrace};
    o.shutdown_limit = kGrace;
    o.stdio.hooks = {.on_spawn = [&started](pid_t, std::string_view) { return ++started; },
                     .on_exit = [&gone](std::uint64_t) { gone.push_back(Clock::now()); }};
    auto m = std::make_unique<Manager>(h.io.get_executor(), o, nullptr, nullptr);
    std::vector<ServerConfig> servers;
    for (const auto* name : {"a", "b", "c", "d"}) {
        servers.push_back(
            fake_stdio(name, {{"FAKE_MCP_IGNORE_EOF", "1"}, {"FAKE_MCP_IGNORE_TERM", "1"}}));
    }
    m->reconcile(servers);
    for (const auto& l : lol::test::run(h.io, m->list({}))) {
        REQUIRE(l.state == "ready");
    }
    SECTION("the destructor") {
        m.reset();
    }
    SECTION("an orderly shutdown") {
        lol::test::run(h.io, m->shutdown());
    }
    SECTION("a shutdown while a reload is closing them") {
        m->reconcile({});
        REQUIRE(lol::test::run_until(h.io, [&m] { return m->servers().empty(); }));
        const auto asked = Clock::now();
        lol::test::run(h.io, m->shutdown());
        CHECK(Clock::now() - asked < 6 * kGrace); // not the reload's exit window: 10, then a grace
    }
    REQUIRE(gone.size() == 4);
    // One after the other, the last would be three graces behind the first.
    CHECK(gone.back() - gone.front() < 2 * kGrace);
}

TEST_CASE("mcp manager: a list of every server does not wait out one that hangs",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    auto o = fast_options();
    o.list_wait = 300ms;
    Manager m(h.io.get_executor(), o, nullptr, nullptr);
    m.reconcile({fake_stdio("hangs", {{"FAKE_MCP_SILENT", "1"}}), fake_stdio("quick")});
    // First on its own: how long python takes to start is not what is tested.
    REQUIRE(listed_one(h, m, "quick").state == "ready");
    const auto listed = lol::test::run(h.io, m.list({}));
    REQUIRE(listed.size() == 2);
    CHECK(listed[0].state == "still connecting: a reminder tells when it is up");
    CHECK(listed[1].state == "ready");
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a server that comes up after its caller stopped waiting is news",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    std::vector<std::string> news;
    Manager m(h.io.get_executor(), fast_options(), nullptr, nullptr);
    m.on_up([&news](std::string text) { news.push_back(std::move(text)); });
    m.reconcile({fake_stdio("slow", {{"FAKE_MCP_DELAY", "0.5"}}), fake_stdio("quick")});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));

    // A call that waits for the dial gets the answer itself: no reminder. The hook may be set from
    // another thread meanwhile (TSan sees both sides).
    {
        const std::jthread setter([&m, &news] {
            for (int i = 0; i < 100; ++i) {
                m.on_up([&news](std::string text) { news.push_back(std::move(text)); });
            }
        });
        CHECK(listed_one(h, m, "quick").state == "ready");
    }
    CHECK(news.empty());

    // The call that dialled `slow` is cancelled before the handshake ends (Esc, a cancelled
    // subagent): the server coming up later is told as a reminder, once.
    boost::asio::cancellation_signal cancel;
    bool returned = false;
    boost::asio::co_spawn(h.io,
                          m.list({"slow"}),
                          boost::asio::bind_cancellation_slot(
                              cancel.slot(), [&returned](auto&&...) { returned = true; }));
    (void)lol::test::run_until(h.io, [] { return false; }, 100ms);
    REQUIRE_FALSE(returned);
    cancel.emit(boost::asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(h.io, [&returned] { return returned; }));
    CHECK(news.empty());
    REQUIRE(lol::test::run_until(h.io, [&news] { return !news.empty(); }));
    CHECK(news ==
          std::vector<std::string>{"mcp server slow is up: its tools are callable via mcp"});
    CHECK(has_line(m.status(), "slow: 8 tools"));
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp manager: a server that never connects is given up after 6 tries", "[tools][mcp]") {
    lol::test::ToolHarness h;
    auto now = Clock::now();
    auto options = fast_options();
    options.cold_backoff = 2s; // as shipped: 2 s · 4^(n-1) between the tries
    options.now = [&now] { return now; };
    Manager m(h.io.get_executor(), options, nullptr, nullptr);
    ServerConfig broken;
    broken.name = "broken";
    broken.command = "lol-no-such-mcp-server";
    m.reconcile({broken});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto state = [&] { return listed_one(h, m, "broken").state; };
    auto wait = 2s;
    for (int tries = 1; tries <= 5; ++tries) {
        const auto s = state();
        INFO(s);
        CHECK(s.starts_with("down: lol-no-such-mcp-server: command not found"));
        CHECK(s.find("gave up") == std::string::npos);
        CHECK(s.find(std::format("next reconnect in {} ms",
                                 std::chrono::milliseconds(wait).count())) != std::string::npos);
        now += wait - 1ms;
        CHECK(state() == s.substr(0, s.find("; next")) + "; next reconnect in 1 ms"); // no dial
        now += 1ms;
        wait *= 4;
    }
    // The sixth failure is the last: what the user sees, and no seventh dial however long one
    // waits.
    constexpr std::string_view kGaveUp =
        "broken: down: lol-no-such-mcp-server: command not found on PATH (gave up after 6 "
        "tries; edit the config to retry)";
    CHECK(state() == kGaveUp.substr(std::string_view("broken: ").size()));
    CHECK(has_line(m.status(), kGaveUp));
    now += 24h;
    CHECK(state() == kGaveUp.substr(std::string_view("broken: ").size()));

    // A config write tries again from the start.
    m.reconcile({broken});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(has_line(m.status(), "broken: not connected"));
    CHECK(state().find("gave up") == std::string::npos);
}

TEST_CASE("mcp manager: the ulsp on PATH is a server when no config has one, and is off with it",
          "[tools][mcp]") {
    lol::test::ToolHarness h;
    auto options = fast_options();
    options.ulsp = "/opt/bin/ulsp";
    Manager m(h.io.get_executor(), options, nullptr, nullptr);
    const auto shown = [&](std::vector<ServerConfig> servers, bool off = false) {
        ParseResult config;
        config.servers = std::move(servers);
        config.ulsp_off = off;
        m.start(std::move(config));
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        return m.status();
    };
    ServerConfig db;
    db.name = "db";
    db.command = "db";
    ServerConfig graph;
    graph.name = "graph";
    graph.command = "ulsp";

    CHECK(shown({}) == std::vector<std::string>{"ulsp (found on PATH): not connected"});
    // Alone it brings no `mcp` tool: that one is offered while there are servers.
    CHECK(m.servers().empty());

    CHECK(shown({db}) ==
          std::vector<std::string>{"db: not connected", "ulsp (found on PATH): not connected"});
    CHECK(m.servers().size() == 2);

    CHECK(shown({graph}) == std::vector<std::string>{"graph: not connected"}); // the user's own
    CHECK(m.servers().size() == 1);
    CHECK(shown({}, true).empty()); // switched off
}

TEST_CASE("mcp manager: grep's ulsp is one that says so, or one whose command runs it",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    lol::test::ToolHarness h;
    const lol::test::FakeUlsp ulsp(h.pad.path());
    auto options = fast_options();
    options.ulsp = ulsp.program();
    Manager m(h.io.get_executor(), options, nullptr, nullptr);
    const auto serve = [&](std::vector<ServerConfig> servers) {
        m.reconcile(std::move(servers));
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    };
    const auto id = [&]() -> std::string {
        const auto r = lol::test::run(h.io, m.code_server(Clock::now() + 10s));
        REQUIRE(r);
        return *r ? (*r)->id : "";
    };
    const auto starts = [&ulsp] { return ulsp.calls().size(); };

    // Behind a name and a command that say nothing it is known once somebody has connected it.
    auto wrapped = ulsp.config("graph");
    wrapped.command = "/bin/sh";
    wrapped.args = {(h.pad.path() / "ulsp").string()};
    serve({fake_stdio("other"), wrapped});
    CHECK(id().empty());
    CHECK(starts() == 0); // nothing was dialled to find out
    CHECK(listed_one(h, m, "graph").state == "ready");
    CHECK(id() == "graph");
    CHECK(starts() == 1);

    // Nor is a script of the repository's started, whatever it is called.
    auto theirs = ulsp.config("theirs");
    theirs.command = "./ulsp";
    serve({theirs});
    CHECK(id().empty());
    CHECK(starts() == 1);

    // The line that repositories ship starts the one on PATH.
    auto line = ulsp.config("line");
    line.command = "sh";
    line.args = {"-c", "command -v ulsp >/dev/null && exec ulsp serve --mcp; exit 1"};
    serve({line});
    const auto with = h.pad.path().string() + ":/usr/bin:/bin";
    const lol::test::ScopedEnv path({{"PATH", with.c_str()}});
    CHECK(id() == "line");
    CHECK(starts() == 2);

    // Another program of that name on PATH says so when it is up, at the first lookup too.
    ulsp.say({{"says", "other"}});
    serve({ulsp.config("namesake")});
    CHECK(id().empty());
    CHECK(starts() == 3);
    CHECK(id().empty());
    CHECK(starts() == 3);
    lol::test::run(h.io, m.shutdown());
}
