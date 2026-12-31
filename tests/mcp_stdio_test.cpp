#include "lol/config/scrub.hpp"
#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/stdio.hpp"
#include "lol/tools/process.hpp"

#include "support/children.hpp"
#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <csignal>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>

using namespace lol::tools::mcp;
using lol::test::fake_stdio;
using lol::test::run;
namespace json = boost::json;
using namespace std::chrono_literals;

namespace {

struct Started {
    std::shared_ptr<Transport> transport;
    std::unique_ptr<Client> client;
};

Started start(boost::asio::io_context& io,
              const ServerConfig& c,
              StdioOptions o = {.exit_wait = 300ms, .kill_grace = 300ms}) {
    auto t = start_stdio(io.get_executor(), c, std::filesystem::current_path(), o);
    REQUIRE(t);
    return Started{.transport = *t, .client = std::make_unique<Client>(*t)};
}

std::string text_of(const json::value& result) {
    return convert_result(result).content;
}

bool gone(pid_t pgid) {
    return lol::tools::group_members(pgid).empty();
}

// lol::test::kWideKey with a blank line behind each of its lines.
constexpr std::string_view kSpacedKey = "one-1111-of-it\n\ntwo-2222-of-it\n\nend-3333-of-it";

std::string with_returns(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += c == '\n' ? "\r\n" : std::string(1, c);
    }
    return out;
}

// What is said of a server that prints `text` and ends. The last line of that: all of it was read.
std::string last_words(std::string_view text,
                       bool on_stderr,
                       const lol::config::Scrubber* known,
                       std::string_view credential = "") {
    const lol::test::TempDir dir;
    std::ofstream(dir / "says", std::ios::binary) << text;
    ServerConfig server;
    server.name = "says";
    server.kind = lol::tools::mcp::Kind::stdio;
    server.command = "/bin/sh";
    server.args = {
        "-c", std::format("cat '{}'{}; exit 1", (dir / "says").string(), on_stderr ? " >&2" : "")};
    if (!credential.empty()) {
        server.env = {{"SERVICE_TOKEN", std::string(credential)}};
    }
    boost::asio::io_context io;
    auto s = start(
        io, server, {.exit_wait = 50ms, .kill_grace = 50ms, .scrubber = [known] { return known; }});
    REQUIRE_FALSE(run(io, s.client->handshake(Clock::now() + 10s)));
    const auto end = text.substr(text.rfind('\n', text.size() - 2) + 1);
    REQUIRE(lol::test::run_until(io, [&s, &end] {
        return s.transport->diagnostics().ends_with(end.substr(0, end.find('\n')));
    }));
    auto said = s.transport->diagnostics();
    run(io, s.transport->close());
    return said;
}

} // namespace

TEST_CASE("mcp stdio: a server that never answers fails the handshake at the deadline",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("silent", {{"FAKE_MCP_SILENT", "1"}}));
    const auto t0 = Clock::now();
    const auto hs = run(io, s.client->handshake(Clock::now() + 500ms));
    REQUIRE_FALSE(hs);
    CHECK(hs.error().kind == RpcError::Kind::timeout);
    CHECK(Clock::now() - t0 < 5s);
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: a missing command fails to start with the reason",
          "[tools][mcp][concurrency]") {
    boost::asio::io_context io;
    ServerConfig c;
    c.name = "nope";
    c.command = "lol-no-such-mcp-server";
    const auto t = start_stdio(io.get_executor(), c, std::filesystem::current_path());
    REQUIRE_FALSE(t);
    CHECK(t.error().find("not found") != std::string::npos);
}

TEST_CASE("mcp stdio: a server on protocol 2024-11-05 is spoken to", "[tools][mcp]") {
    // Most published stdio servers still answer the first protocol version; over stdio the tools
    // calls are the same.
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("fake", {{"FAKE_MCP_PROTOCOL", "2024-11-05"}}));
    const auto hs = run(io, s.client->handshake(Clock::now() + 10s));
    REQUIRE(hs);
    CHECK(hs->protocol == "2024-11-05");
    const auto echo =
        run(io, s.client->call("echo", json::object{{"text", "hi"}}, Clock::now() + 10s));
    REQUIRE(echo);
    CHECK(text_of(*echo) == R"({"text": "hi"})");
}

TEST_CASE("mcp stdio: a pagination cycle is refused", "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("cycle", {{"FAKE_MCP_CYCLE", "1"}}));
    const auto hs = run(io, s.client->handshake(Clock::now() + 10s));
    REQUIRE_FALSE(hs);
    CHECK(hs.error().message.find("pagination cycle") != std::string::npos);
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: handshake reads every page, skips the banner, drops a bad tool",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("fake", {{"FAKE_MCP_PAGES", "3"}, {"FAKE_MCP_BAD_TOOL", "1"}}));
    const auto hs = run(io, s.client->handshake(Clock::now() + 10s));
    REQUIRE(hs);
    CHECK(hs->server_name == "fake");
    CHECK(hs->tools.size() == 8);
    CHECK(hs->dropped.size() == 1);

    SECTION("calls: echo, error result, one image, unknown tool") {
        const auto echo =
            run(io, s.client->call("echo", json::object{{"text", "hi"}}, Clock::now() + 10s));
        REQUIRE(echo);
        CHECK(text_of(*echo) == R"({"text": "hi"})");
        const auto failed = run(io, s.client->call("fail", {}, Clock::now() + 10s));
        REQUIRE(failed);
        CHECK(convert_result(*failed).is_error);
        const auto img = run(io, s.client->call("image", {}, Clock::now() + 10s));
        REQUIRE(img);
        CHECK(convert_result(*img).image.has_value());
        const auto unknown = run(io, s.client->call("nope", {}, Clock::now() + 10s));
        REQUIRE_FALSE(unknown);
        CHECK(unknown.error().code == -32602);
    }

    SECTION("a slow call times out and the connection stays usable") {
        const auto slow =
            run(io, s.client->call("slow", json::object{{"seconds", 1}}, Clock::now() + 200ms));
        REQUIRE_FALSE(slow);
        CHECK(slow.error().kind == RpcError::Kind::timeout);
        CHECK(s.transport->alive());
        const auto echo = run(io, s.client->call("echo", {}, Clock::now() + 10s));
        CHECK(echo.has_value());
    }

    SECTION("list_changed arrives as a notification") {
        int notified = 0;
        s.transport->on_notification([&notified](const std::string& m, const json::value&) {
            notified += m == "notifications/tools/list_changed" ? 1 : 0;
        });
        REQUIRE(run(io, s.client->call("trigger_change", {}, Clock::now() + 10s)));
        CHECK(notified == 1);
        const auto again = run(io, s.client->list_tools(Clock::now() + 10s));
        REQUIRE(again);
        CHECK(again->tools.size() == 9);
    }
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: a cancelled call sends notifications/cancelled and reports cancelled",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    const lol::test::TempDir dir;
    auto s = start(io, fake_stdio("fake", {{"FAKE_MCP_NOTES", (dir / "notes.jsonl").string()}}));
    REQUIRE(run(io, s.client->handshake(Clock::now() + 10s)));
    boost::asio::cancellation_signal cancel;
    std::optional<std::expected<json::value, RpcError>> out;
    boost::asio::co_spawn(
        io,
        s.client->call("slow", json::object{{"seconds", 2}}, Clock::now() + 30s),
        boost::asio::bind_cancellation_slot(
            cancel.slot(), [&out](std::exception_ptr e, std::expected<json::value, RpcError> r) {
                REQUIRE_FALSE(e);
                out = std::move(r);
            }));
    io.restart();
    io.run_for(100ms);
    cancel.emit(boost::asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(io, [&out] { return out.has_value(); }));
    const auto got = lol::test::must(std::move(out));
    REQUIRE_FALSE(got);
    CHECK(got.error().kind == RpcError::Kind::cancelled);
    // The server must be told: the notice names the cancelled request (initialize = 1,
    // tools/list = 2, the call = 3). The fake reads it once its 2 s sleep ends.
    const auto told = [&dir] {
        return lol::test::slurp(dir, "notes.jsonl")
                   .find(
                       R"("method": "notifications/cancelled", "params": {"reason": "cancelled", )"
                       R"("requestId": 3})") != std::string::npos;
    };
    CHECK(lol::test::run_until(io, told));
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: the env is a closed floor plus the declared env", "[tools][mcp]") {
    ServerConfig c;
    c.env = {{"TOKEN", "abc"}, {"PATH", "/declared"}};
    const auto env = server_environment(c, [](std::string_view n) -> std::optional<std::string> {
        if (n == "PATH" || n == "HOME" || n == "XDG_RUNTIME_DIR" || n == "OPENAI_API_KEY") {
            return std::string("v");
        }
        return std::nullopt;
    });
    CHECK(std::ranges::find(env, "TOKEN=abc") != env.end());
    CHECK(std::ranges::find(env, "PATH=/declared") != env.end());
    CHECK(std::ranges::find(env, "HOME=v") != env.end());
    // Where the sockets are: without it ulsp starts a daemon beside the one the user has.
    CHECK(std::ranges::find(env, "XDG_RUNTIME_DIR=v") != env.end());
    CHECK(std::ranges::none_of(
        env, [](const std::string& kv) { return kv.starts_with("OPENAI_API_KEY"); }));
}

TEST_CASE("mcp stdio: shutdown leaves no process of the server's group, grandchild included",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("fake", {{"FAKE_MCP_IGNORE_EOF", "1"}}));
    REQUIRE(run(io, s.client->handshake(Clock::now() + 10s)));
    const auto who = run(io, s.client->call("whoami", {}, Clock::now() + 10s));
    REQUIRE(who);
    std::istringstream ids(text_of(*who));
    pid_t pid = 0;
    pid_t pgid = 0;
    ids >> pid >> pgid;
    CHECK(pid == pgid); // its own process group
    REQUIRE(run(io, s.client->call("spawn_child", {}, Clock::now() + 10s)));
    CHECK(lol::tools::group_members(pgid).size() >= 2);
    run(io, s.transport->close()); // ignores EOF → the ladder kills the group
    CHECK(lol::test::run_until(io, [pgid] { return gone(pgid); }, 5s));
    CHECK(lol::tools::zombie_children().empty());
}

TEST_CASE("mcp stdio: what a server left in a process group of its own ends with it",
          "[tools][mcp][concurrency]") {
    // Failure first: `timeout` leads a group of its own, the server's own group was empty, and
    // the helper outlived the session.
    const lol::test::TempDir dir;
    const auto pid_file = dir / "pid";
    boost::asio::io_context io;
    ServerConfig c = fake_stdio("fake", {});
    c.command = "/bin/sh";
    c.args = {"-c",
              "timeout 60 sh -c 'echo $$ > " + (dir / "new").string() + " && mv " +
                  (dir / "new").string() + " " + pid_file.string() + " && sleep 60' & exit 0"};
    auto s = start(io, c);
    REQUIRE(lol::test::run_until(io, [&] { return std::filesystem::exists(pid_file); }, 10s));
    pid_t helper = 0;
    std::ifstream(pid_file) >> helper;
    REQUIRE(helper > 0);
    run(io, s.transport->close());
    CHECK(lol::test::run_until(io, [helper] { return lol::test::ended(helper); }, 10s));
}

TEST_CASE("mcp stdio: dropping the last handle of an idle server kills it",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("fake"));
    REQUIRE(run(io, s.client->handshake(Clock::now() + 10s)));
    const auto who = run(io, s.client->call("whoami", {}, Clock::now() + 10s));
    REQUIRE(who);
    std::istringstream ids(text_of(*who));
    pid_t pid = 0;
    pid_t pgid = 0;
    ids >> pid >> pgid;
    REQUIRE(pgid > 0);
    s.client.reset();
    s.transport.reset(); // no close(): the readers alone must not keep the server alive
    CHECK(lol::test::run_until(io, [pgid] { return gone(pgid); }, 5s));
}

TEST_CASE("mcp stdio: a server that dies is reported with its stderr tail",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("fake"));
    REQUIRE(run(io, s.client->handshake(Clock::now() + 10s)));
    const auto who = run(io, s.client->call("whoami", {}, Clock::now() + 10s));
    REQUIRE(who);
    std::istringstream ids(text_of(*who));
    pid_t pid = 0;
    ids >> pid;
    ::kill(pid, SIGKILL);
    REQUIRE(lol::test::run_until(io, [&s] { return !s.transport->alive(); }, 5s));
    const auto r = run(io, s.client->call("echo", {}, Clock::now() + 10s));
    REQUIRE_FALSE(r);
    CHECK(r.error().kind == RpcError::Kind::transport);
    CHECK(s.transport->diagnostics().find("stderr is alive") != std::string::npos);
    run(io, s.transport->close());
    CHECK(lol::tools::zombie_children().empty());
}

TEST_CASE("mcp stdio: after close a new request fails at once, not at its deadline",
          "[tools][mcp][concurrency]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("fake"));
    REQUIRE(run(io, s.client->handshake(Clock::now() + 10s)));
    run(io, s.transport->close());
    CHECK_FALSE(s.transport->alive());
    // A deadline no test waits out: the answer comes from the closed state, not the clock.
    const auto r = run(io, s.transport->request("tools/list", nullptr, Clock::now() + 600s));
    REQUIRE_FALSE(r);
    CHECK(r.error().kind == RpcError::Kind::transport);
}

TEST_CASE("mcp stdio: a configured credential printed on stderr is redacted in diagnostics",
          "[tools][mcp]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io,
                   fake_stdio("fake",
                              {{"SERVICE_TOKEN", "svc-s3cr3t-5150"},
                               {"FAKE_MCP_STDERR_ENV", "SERVICE_TOKEN"}}));
    const auto hs = run(io, s.client->handshake(Clock::now() + 10s));
    REQUIRE_FALSE(hs);
    REQUIRE(lol::test::run_until(
        io, [&s] { return s.transport->diagnostics().find("bad key") != std::string::npos; }));
    const auto said = s.transport->diagnostics() + describe(hs.error());
    CHECK(said.find("svc-s3cr3t-5150") == std::string::npos);
    CHECK(said.contains(lol::config::kRedacted));
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: a multi-line credential across the stderr cut is redacted whole",
          "[tools][mcp]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    const std::string token = "k1-part\nk2-part\nk3-part\nk4-part\nk5-part\nk6-s3cr3t-tail";
    auto s = start(
        io,
        fake_stdio("fake", {{"SERVICE_TOKEN", token}, {"FAKE_MCP_STDERR_ENV", "SERVICE_TOKEN"}}));
    const auto hs = run(io, s.client->handshake(Clock::now() + 10s));
    REQUIRE_FALSE(hs);
    REQUIRE(lol::test::run_until(
        io, [&s] { return s.transport->diagnostics().find("bad key") != std::string::npos; }));
    const auto said = s.transport->diagnostics();
    CHECK(said.find("s3cr3t") == std::string::npos);
    CHECK(said.find("k5-part") == std::string::npos);
    CHECK(said.contains(lol::config::kRedacted));
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: a key on the edge of what is kept of a server's words is redacted whole",
          "[tools][mcp]") {
    // Failure first: the last 8 KB were kept and only then searched, and began inside of it.
    for (const std::string token : {"q7Zx", "q7ZxW4p", "q7Zx-W4pR-abcd-efgh-JKLM"}) {
        const lol::config::Scrubber known{std::vector<std::string>{token}};
        for (const bool own : {true, false}) {
            CAPTURE(token, own);
            if (!own && token.size() < lol::config::kMinSecretLength) {
                continue; // no key to lol
            }
            const auto half = token.size() / 2;
            const auto said = last_words(
                std::format(
                    "{}{}{}\ndone",
                    std::string(9000, '0'),
                    token,
                    std::string((8UZ * 1024) - half - std::string_view("\ndone").size(), '0')),
                true,
                own ? nullptr : &known,
                own ? std::string_view(token) : "");
            CHECK_FALSE(said.contains(token.substr(token.size() - half)));
        }
    }
}

TEST_CASE("mcp stdio: a key longer than a private key is known on the edge of what is kept",
          "[tools][mcp]") {
    // As much is held in front of the edge as the longest key is long. How much more there is
    // depends on how much came: some of these have no byte more.
    const auto key = lol::test::pem_body(40UZ * 1024, 1000);
    const lol::config::Scrubber known{std::vector<std::string>{key}};
    const auto last = key.substr(key.size() - 13, 12);
    for (const bool on_stderr : {true, false}) {
        const auto edge = on_stderr ? 8UZ * 1024 : 64UZ * 1024;
        for (const std::size_t before : {60'000UZ, 80'000UZ, 100'000UZ, 120'000UZ, 140'000UZ}) {
            for (const bool own : {true, false}) {
                CAPTURE(on_stderr, before, own);
                const auto said = last_words(lol::test::plain_lines(before) + key +
                                                 std::string(edge - 500, '\n') + "no luck\n",
                                             on_stderr,
                                             own ? nullptr : &known,
                                             own ? std::string_view(key) : "");
                CHECK_FALSE(said.contains(last));
                CHECK(said.ends_with("no luck"));
            }
        }
    }
}

TEST_CASE("mcp stdio: a server's last words have no part of a key", "[tools][mcp]") {
    // Failure first: the last five lines were picked of what had only the server's own credentials
    // taken out, each by its exact bytes, and those before lol's keys: what stayed of one that has
    // such a value in it was none any more. And blank lines on stdout were let go, also a key's.
    const std::string wide(lol::test::kWideKey);
    const std::string spaced(kSpacedKey);
    const std::string one(lol::test::kFakeKey);
    const auto pem = std::format("{}\n{}", lol::test::kPemBegin, lol::test::pem_body(640, 64));
    const std::string shape = "sk-ABCD1234efgh5678IJKL9012";
    const std::string mark(lol::config::kRedacted);
    // A line whose first 12 KB, which are held, end in the key, and are short once marked.
    const auto letters = lol::test::pem_letters(12'200);
    const auto held = letters + std::string((12UZ * 1024) - letters.size() - 6, '.') + one;

    struct Case {
        std::string_view name;
        std::vector<std::string> known; // to lol
        std::string own;                // the server's credential
        std::string says;
        std::vector<std::string> hidden;
        std::string shown; // empty: whatever it is
    };

    const std::vector<std::string> lines{"1111", "2222", "3333"};
    const std::vector<Case> cases{
        {"a private key", {}, "", pem, {}, ""},
        {"lol's", {wide}, "", wide, lines, mark},
        {"lol's, with returns", {wide}, "", with_returns(wide), lines, mark},
        {"lol's, with blank lines", {spaced}, "", spaced, lines, mark},
        {"lol's, with both", {spaced}, "", with_returns(spaced), lines, mark},
        {"the server's", {}, wide, wide, lines, mark},
        {"the server's, with returns", {}, wide, with_returns(wide), lines, mark},
        {"the server's, with blank lines", {}, spaced, spaced, lines, mark},
        {"a value in a key of lol's", {one}, "0123", "bad " + one, {"KEY-", "4567"}, "bad " + mark},
        {"a value in a known shape", {}, "1234", "bad " + shape, {"sk-", "efgh"}, "bad " + mark},
        {"a key of lol's in a value", {one}, "<" + one + ">", "<" + one + ">", {"KEY-"}, mark},
        {"over the cut of a line", {}, "", std::string(185, 'x') + " " + shape, {"sk-"}, ""},
        {"over the end of what is held of it", {letters, one}, "", held, {"KEY-"}, ""},
        {"none",
         {},
         "",
         "a\n\nb\n \nc\nd\n\n" + std::string(100, 'e'),
         {},
         "b\nc\nd\n" + std::string(100, 'e')},
    };
    for (const bool on_stderr : {false, true}) {
        for (const auto& [name, keys, own, says, hidden, shown] : cases) {
            CAPTURE(name, on_stderr);
            const lol::config::Scrubber known{keys};
            const auto said = last_words(says + "\nno luck\n", on_stderr, &known, own);
            INFO(said);
            CHECK_FALSE(lol::test::holds_part_of_pem(said));
            CHECK(std::ranges::none_of(
                hidden, [&said](const std::string& part) { return said.contains(part); }));
            if (!shown.empty()) {
                CHECK(said.ends_with(
                    std::format("{}: {}\nno luck", on_stderr ? "; stderr" : "; stdout", shown)));
            }
        }
    }
}

TEST_CASE("mcp stdio: a key in a server's error is found before its credentials are marked",
          "[tools][mcp]") {
    // Failure first: `KEY-[redacted]456789`, a key to nobody.
    boost::asio::io_context io;
    ServerConfig server;
    server.name = "refuses";
    server.kind = lol::tools::mcp::Kind::stdio;
    server.command = "/bin/sh";
    server.args = {"-c",
                   std::format(R"(read -r _; echo '{{"jsonrpc":"2.0","id":1,"error":)"
                               R"({{"code":-32000,"message":"bad {}"}}}}'; read -r _)",
                               lol::test::kFakeKey)};
    server.env = {{"PART", "0123"}};
    auto s = start(io, server, {.exit_wait = 300ms, .kill_grace = 300ms, .scrubber = [] {
                                    return lol::test::fake_keys();
                                }});
    const auto r = run(io, s.transport->request("tools/list", nullptr, Clock::now() + 10s));
    REQUIRE_FALSE(r);
    CHECK(r.error().message == std::format("bad {}", lol::config::kRedacted));
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: of a long line on stdout a server's last words have the start",
          "[tools][mcp]") {
    ServerConfig server;
    server.name = "says";
    server.kind = lol::tools::mcp::Kind::stdio;
    server.command = "/bin/sh";
    server.args = {
        "-c",
        "for i in 1 2 3 4 5 6; do printf \"$i:\"; head -c 100000 /dev/zero | tr '\\0' x; "
        "echo; done; exit 1"};
    boost::asio::io_context io;
    auto s = start(io, server);
    REQUIRE_FALSE(run(io, s.client->handshake(Clock::now() + 10s)));
    std::string want;
    for (int i = 2; i <= 6; ++i) {
        want += std::format("{}{}:{}", want.empty() ? "" : "\n", i, std::string(198, 'x'));
    }
    REQUIRE(lol::test::run_until(io, [&s] { return s.transport->diagnostics().contains("\n6:"); }));
    CHECK(s.transport->diagnostics().ends_with("; stdout: " + want));
    run(io, s.transport->close());
}

TEST_CASE("mcp stdio: cancelling a call whose write is blocked still kills the server",
          "[tools][mcp][concurrency][slow]") {
    if (lol::test::python3().empty()) {
        SKIP("python3 not installed");
    }
    boost::asio::io_context io;
    auto s = start(io, fake_stdio("fake"));
    REQUIRE(run(io, s.client->handshake(Clock::now() + 10s)));
    const auto who = run(io, s.client->call("whoami", {}, Clock::now() + 10s));
    REQUIRE(who);
    std::istringstream ids(text_of(*who));
    pid_t pid = 0;
    pid_t pgid = 0;
    ids >> pid >> pgid;
    REQUIRE(pgid > 0);
    // The server stops reading stdin; an 8 MiB argument then fills the pipe and blocks the write.
    boost::asio::co_spawn(io,
                          s.client->call("stall", {}, Clock::now() + 30s),
                          [](const std::exception_ptr&, std::expected<json::value, RpcError>) {});
    boost::asio::cancellation_signal cancel;
    std::optional<std::expected<json::value, RpcError>> out;
    boost::asio::co_spawn(
        io,
        s.client->call(
            "echo", json::object{{"text", std::string(8UZ << 20, 'x')}}, Clock::now() + 30s),
        boost::asio::bind_cancellation_slot(
            cancel.slot(), [&out](std::exception_ptr e, std::expected<json::value, RpcError> r) {
                REQUIRE_FALSE(e);
                out = std::move(r);
            }));
    io.restart();
    io.run_for(300ms);
    cancel.emit(boost::asio::cancellation_type::terminal);
    REQUIRE(lol::test::run_until(io, [&out] { return out.has_value(); }));
    const auto got = lol::test::must(std::move(out));
    REQUIRE_FALSE(got);
    CHECK(got.error().kind == RpcError::Kind::cancelled);
    CHECK_FALSE(s.transport->alive());
    CHECK(lol::test::run_until(io, [pgid] { return gone(pgid); }, 5s));
    run(io, s.transport->close());
}
