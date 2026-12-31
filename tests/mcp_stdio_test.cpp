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
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <csignal>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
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

// What a handshake is told of a server that prints `text` and ends.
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
    // Waits longer than any machine is slow: each ends with what it waits for.
    auto s = start(
        io, server, {.exit_wait = 20s, .kill_grace = 20s, .drain_wait = 20s, .scrubber = [known] {
                         return known;
                     }});
    const auto r = run(io, s.client->handshake(Clock::now() + 60s));
    REQUIRE_FALSE(r);
    auto said = describe(r.error());
    INFO(said);
    CHECK(said.contains("server exited (1)"));
    const auto end = text.substr(text.rfind('\n', text.size() - 2) + 1);
    CHECK(said.ends_with(end.substr(0, end.find('\n'))));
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
    c.args = {"-c", // it exits once the helper is there: with it that ends
              std::format("timeout 60 sh -c 'echo $$ > {0}/new && mv {0}/new {1} && sleep 60' &\n"
                          "while [ ! -e {1} ]; do sleep 0.01; done",
                          dir.path().string(),
                          pid_file.string())};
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
    const auto key = lol::test::pem_body(80UZ * 1024, 1000);
    const lol::config::Scrubber known{std::vector<std::string>{key}};
    const auto line = key.substr(key.rfind('\n', key.size() - 2) + 1); // its last one
    for (const bool on_stderr : {true, false}) {
        // The edge goes through the key, and of the last lines one is the key's.
        const auto behind = on_stderr
                                ? std::string((8UZ * 1024) - 500, '\n')
                                : std::string(12'000, 'x') + '\n' + std::string(12'000, 'y') + '\n';
        for (const std::size_t before : {60'000UZ, 80'000UZ, 100'000UZ, 120'000UZ, 140'000UZ}) {
            for (const bool own : {true, false}) {
                CAPTURE(on_stderr, before, own);
                const auto said =
                    last_words(lol::test::plain_lines(before) + key + behind + "no luck\n",
                               on_stderr,
                               own ? nullptr : &known,
                               own ? std::string_view(key) : "");
                CHECK_FALSE(said.contains(line.substr(0, 12)));
                CHECK_FALSE(said.contains(line.substr(line.size() - 13, 12)));
                CHECK(said.contains(lol::config::kRedacted));
                CHECK(said.ends_with("no luck"));
            }
        }
    }
}

TEST_CASE("mcp stdio: blank lines on stdout do not push out why a server ended", "[tools][mcp]") {
    // Failure first: each was held as it came, and 64 KB of them were all that was held.
    const auto many = std::string(70'000, '\n');
    std::string wide;
    for (int i = 0; i < 6; ++i) {
        wide += std::string(12'000, ' ') + '\n';
    }
    for (const auto& blank : {many, wide}) {
        CHECK(last_words("fatal: no luck\n" + blank + "bye\n", false, nullptr)
                  .ends_with("; stdout: fatal: no luck\nbye"));
    }
}

TEST_CASE("mcp stdio: a key of a known shape is one behind what is let go of a line, too",
          "[tools][mcp]") {
    // Failure first: the two ends of the line stood side by side, and no word started there.
    std::string own;
    while (own.size() < 17'000) {
        own += std::format("{:x}-", own.size() * 7919);
    }
    own += 'z'; // a letter: behind it no word starts
    const auto far = std::max(lol::config::longest_secret(nullptr), own.size()); // StdioTransport
    const auto ends = 3 * far;
    for (auto at = ends - 2; at <= ends + 2; ++at) {
        CAPTURE(at, ends);
        auto line = own + own;
        line.resize(at, 'x');
        line += " sk-ABCD1234efgh5678IJKL9012 " + std::string(far, 'y');
        const auto said = last_words(line + "\nbye\n", false, nullptr, own);
        INFO(said);
        CHECK_FALSE(said.contains("sk-ABCD"));
        CHECK(said.ends_with("\nbye"));
    }
}

TEST_CASE("mcp stdio: a key of one letter has no part in a longer row of it", "[tools][mcp]") {
    // Failure first: the row is one span, so all behind the start of the line was let go, and what
    // was left of it was too short for the key.
    const std::string own(300, 'q');
    const auto far = lol::config::longest_secret(nullptr); // StdioTransport's
    for (const auto size : {4 * far, (4 * far) + 1, (5 * far) + 299, (7 * far) - 1}) {
        CAPTURE(size);
        const auto said =
            last_words("on " + std::string(size, 'q') + "\nbye\n", false, nullptr, own);
        INFO(said);
        CHECK(said.contains("; stdout: on «redacted»"));
        CHECK_FALSE(said.contains("qq"));
        CHECK(said.ends_with("\nbye"));
    }
}

TEST_CASE("mcp stdio: of a key of a known shape that goes on and on nothing is shown",
          "[tools][mcp]") {
    // Failure first: a mark stood for its start, and the rest behind that was a word like any
    // other.
    const auto far = lol::config::longest_secret(nullptr); // StdioTransport's
    std::string tail;
    while (tail.size() < 9 * far) {
        tail += "aB3dE6gH9";
    }
    for (const auto at : {std::size_t{0}, std::size_t{190}, far, 2 * far, (3 * far) - 30}) {
        for (const auto size : {(3 * far) + 201, 4 * far, (4 * far) + 7, 8 * far}) {
            CAPTURE(at, size);
            const auto said = last_words(std::string(at, '.') + " sk-" + tail.substr(0, size) +
                                             " and more\nbye\n",
                                         false,
                                         nullptr);
            INFO(said);
            CHECK_FALSE(said.contains("aB3"));
            CHECK_FALSE(said.contains("gH9"));
            CHECK(said.ends_with("\nbye"));
        }
    }
}

TEST_CASE("mcp stdio: of a line on stdout no half mark is shown", "[tools][mcp]") {
    const auto said =
        last_words(std::string(195, 'x') + " sk-ABCD1234efgh5678IJKL9012\nbye\n", false, nullptr);
    CHECK(said.ends_with("; stdout: " + std::string(195, 'x') + " \nbye"));
}

namespace {

// A server that ends while another process, of a session of its own, has its `stream`; that one
// prints `words` on it once the test lets it, or is over.
struct LateWords {
    lol::test::TempDir dir;
    ServerConfig server;
    // Longer than any machine is slow: the wait ends with the words.
    StdioOptions options{.exit_wait = 20s, .kill_grace = 300ms, .drain_wait = 20s};

    // `first` and `then`: what the server does itself, before the other one is there and after.
    explicit LateWords(int stream,
                       std::string_view first = "",
                       std::string_view words = "fatal: no luck\n",
                       std::string_view then = "exit 1") {
        std::ofstream(dir / "words") << words;
        server.name = "late";
        server.kind = lol::tools::mcp::Kind::stdio;
        server.command = "/bin/sh";
        const auto other = stream == 1 ? "2>&-" : ">&-";
        // The server ends once the other one is out of its session, which ends with it. macOS has
        // no `setsid`, but a perl.
        server.args = {
            "-c",
            std::format(
                "{0}\n"
                "own() {{ if command -v setsid >/dev/null 2>&1; then exec setsid \"$@\"; fi\n"
                "exec perl -MPOSIX -e 'POSIX::setsid(); exec @ARGV' \"$@\"; }}\n"
                "own sh -c ': > \"{1}/left\"; while [ -d \"{1}\" ] && [ ! -e \"{1}/go\" ]; do "
                "sleep 0.01; done; cat \"{1}/words\" >&{2}' <&- {3} &\n"
                "while [ ! -e '{1}/left' ]; do sleep 0.01; done\n{4}",
                first,
                dir.path().string(),
                stream,
                other,
                then)};
    }

    LateWords(const LateWords&) = delete;
    LateWords& operator=(const LateWords&) = delete;
    LateWords(LateWords&&) = delete;
    LateWords& operator=(LateWords&&) = delete;

    ~LateWords() { let_go(); } // nobody else ends that process

    void let_go() const { std::ofstream(dir / "go") << "\n"; }
};

} // namespace

TEST_CASE("mcp stdio: a server's last words are waited for as it ends",
          "[tools][mcp][concurrency]") {
    // Failure first: its end was told as it was reaped, whatever stood in its pipes yet. Now and
    // then that was the reason.
    boost::asio::io_context io;
    SECTION("on stderr, also for who asks when it is gone") {
        const LateWords late(2);
        auto s = start(io, late.server, late.options);
        auto asked = boost::asio::co_spawn(
            io, s.client->handshake(Clock::now() + 60s), boost::asio::use_future);
        REQUIRE(lol::test::run_until(io, [&s] { return !s.transport->alive(); }));
        auto after = boost::asio::co_spawn(
            io, s.transport->request("ping", nullptr, Clock::now() + 60s), boost::asio::use_future);
        io.run_for(50ms);
        CHECK(asked.wait_for(0s) != std::future_status::ready);
        late.let_go();
        REQUIRE(lol::test::run_until(io, [&] {
            return asked.wait_for(0s) == std::future_status::ready &&
                   after.wait_for(0s) == std::future_status::ready;
        }));
        const auto first = asked.get();
        const auto second = after.get();
        REQUIRE_FALSE(first);
        REQUIRE_FALSE(second);
        CHECK(describe(first.error()).ends_with("server exited (1); stderr: fatal: no luck"));
        CHECK(second.error().message == "server exited (1); stderr: fatal: no luck");
        run(io, s.transport->close());
    }
    SECTION("on stdout, when a write to it is what fails") {
        const LateWords late(1, "exec <&-");
        auto s = start(io, late.server, late.options);
        REQUIRE(
            lol::test::run_until(io, [&] { return std::filesystem::exists(late.dir / "left"); }));
        auto asked = boost::asio::co_spawn(
            io, s.client->handshake(Clock::now() + 60s), boost::asio::use_future);
        REQUIRE(lol::test::run_until(io, [&s] { return !s.transport->alive(); }));
        io.run_for(50ms);
        CHECK(asked.wait_for(0s) != std::future_status::ready);
        late.let_go();
        REQUIRE(lol::test::run_until(
            io, [&] { return asked.wait_for(0s) == std::future_status::ready; }));
        const auto r = asked.get();
        REQUIRE_FALSE(r);
        CHECK(describe(r.error()).ends_with("; stdout: fatal: no luck"));
        run(io, s.transport->close());
    }
    SECTION("not for ever") {
        LateWords late(2);
        late.options.drain_wait = 100ms;
        const auto t0 = Clock::now();
        auto s = start(io, late.server, late.options);
        const auto r = run(io, s.client->handshake(Clock::now() + 60s));
        REQUIRE_FALSE(r);
        CHECK(describe(r.error()).ends_with("server exited (1)"));
        // Failure first: the exit of one that was gone already was waited for, all of exit_wait.
        run(io, s.transport->close());
        CHECK(Clock::now() - t0 < 15s);
    }
}

TEST_CASE("mcp stdio: a server is over when its process is, whoever holds its pipes",
          "[tools][mcp][concurrency]") {
    // Failure first: only the end of its stdout told, or a write that failed. A server that took a
    // call and died was waited for until the call's deadline while another process had that stdout.
    constexpr std::string_view kTakes = "read -r _";
    boost::asio::io_context io;
    const auto ask = [&io](const Started& s) {
        return boost::asio::co_spawn(
            io,
            s.transport->request("tools/call", nullptr, Clock::now() + 60s),
            boost::asio::use_future);
    };
    const auto over = [&io](const Started& s) {
        return lol::test::run_until(io, [&s] { return !s.transport->alive(); });
    };
    const auto told = [&io](const auto& asked) {
        return lol::test::run_until(
            io, [&asked] { return asked.wait_for(0s) == std::future_status::ready; });
    };
    SECTION("in the handshake, with its last words") {
        const LateWords late(1, kTakes);
        auto s = start(io, late.server, late.options);
        auto asked = boost::asio::co_spawn(
            io, s.client->handshake(Clock::now() + 60s), boost::asio::use_future);
        REQUIRE(over(s));
        late.let_go();
        REQUIRE(told(asked));
        const auto r = asked.get();
        REQUIRE_FALSE(r);
        CHECK(describe(r.error()).ends_with("server exited (1); stdout: fatal: no luck"));
        run(io, s.transport->close());
    }
    SECTION("a last line without its break is one of them") {
        LateWords late(1, "read -r _; printf 'fatal: no luck'");
        late.options.drain_wait = 200ms;
        auto s = start(io, late.server, late.options);
        auto asked = ask(s);
        REQUIRE(told(asked));
        const auto r = asked.get();
        REQUIRE_FALSE(r);
        CHECK(r.error().message == "server exited (1); stdout: fatal: no luck");
        run(io, s.transport->close());
    }
    SECTION("an answer that is still in its stdout is one") {
        const LateWords late(1,
                             kTakes,
                             R"({"jsonrpc":"2.0","id":1,"result":{"is":"here"}})"
                             "\n");
        auto s = start(io, late.server, late.options);
        auto asked = ask(s);
        REQUIRE(over(s));
        CHECK(asked.wait_for(0s) != std::future_status::ready);
        late.let_go();
        REQUIRE(told(asked));
        const auto r = asked.get();
        REQUIRE(r);
        CHECK(*r == json::value{{"is", "here"}});
        run(io, s.transport->close());
    }
    SECTION("closed while its last words are waited for") {
        const LateWords late(1, kTakes);
        auto s = start(io, late.server, late.options);
        auto asked = ask(s);
        REQUIRE(over(s));
        const auto t0 = Clock::now();
        run(io, s.transport->close());
        REQUIRE(told(asked));
        CHECK(asked.get().error().message == "closed");
        CHECK(Clock::now() - t0 < 15s); // exit_wait and drain_wait are 20 s
    }
    // Failure first: who read its stdout waited on, and the transport with it.
    const auto left = [&io](Started& s) {
        s = {};
        io.restart();
        io.run_for(10s);
        return !io.stopped(); // else out of work, and not of time
    };
    SECTION("nothing is left of it once it is dropped") {
        LateWords late(1, kTakes);
        late.options.drain_wait = 50ms;
        auto s = start(io, late.server, late.options);
        auto asked = ask(s);
        REQUIRE(told(asked));
        CHECK_FALSE(asked.get());
        CHECK_FALSE(left(s));
    }
    SECTION("nor of one that is dropped alive") {
        const LateWords late(1, "", "", "exec cat > /dev/null");
        auto s = start(io, late.server, late.options);
        REQUIRE(
            lol::test::run_until(io, [&] { return std::filesystem::exists(late.dir / "left"); }));
        CHECK(s.transport->alive());
        CHECK_FALSE(left(s));
    }
}

TEST_CASE("mcp stdio: a last line on stdout without its break is one", "[tools][mcp]") {
    // Failure first: it was dropped, and nothing said why the server ended.
    CHECK(last_words("a banner\nfatal: no luck", false, nullptr)
              .ends_with("; stdout: a banner\nfatal: no luck"));
}

TEST_CASE("mcp stdio: a server's last words have no part of a key", "[tools][mcp]") {
    // Failure first: the last five lines were picked of what had only the server's own credentials
    // taken out, each by its exact bytes, and those before lol's keys: what stayed of one that has
    // such a value in it was none any more. And blank lines on stdout were let go, also a key's.
    const std::string wide(lol::test::kWideKey);
    const std::string spaced(kSpacedKey);
    // Others with lines that are blank, and one that begins with them.
    const std::string blanks = "one-1111-of-it\n   \ntwo-2222-of-it\n\t\nend-3333-of-it";
    const std::string gap = "one-1111-of-it\n\n\n\n\n\ntwo-2222-of-it\n\n\n\n\n\n\nend-3333-of-it";
    const std::string indented = "  \n\n one-1111-of-it\ntwo-2222-of-it\nend-3333-of-it";
    const std::string listed = "one-1111-of-it\n[]\ntwo-2222-of-it\n[3]\nend-3333-of-it";
    const std::string far(70'000, '\n');
    const std::string longer(40'000, 'x');
    const std::string small = "q-1\nz-2"; // shorter than any key of lol's
    const std::string one(lol::test::kFakeKey);
    const auto pem = std::format("{}\n{}", lol::test::kPemBegin, lol::test::pem_body(640, 64));
    const std::string shape = "sk-ABCD1234efgh5678IJKL9012";
    const std::string mark(lol::config::kRedacted);
    // A line of which the middle is let go, from within a key to within one, and which is short
    // once it is marked: so much is held at either end as the longest key is long, behind the
    // start.
    const auto letters = lol::test::pem_letters(20'000);
    auto held = letters;
    while (held.size() < 200 + letters.size() + one.size()) {
        held += one;
    }
    held.resize(200 + (3 * letters.size()) - 4, 'x');
    held += one + std::string(letters.size() - 10, 'y');

    struct Case {
        std::string_view name;
        std::vector<std::string> known; // to lol
        std::string own;                // the server's credential
        std::string says;
        std::vector<std::string> hidden;
        std::string shown; // empty: whatever it is
    };

    const std::vector<std::string> lines{"-1111-", "-2222-", "-3333-"};
    const std::vector<Case> cases{
        {"a private key", {}, "", pem, {}, ""},
        {"lol's", {wide}, "", wide, lines, mark},
        {"lol's, with returns", {wide}, "", with_returns(wide), lines, mark},
        {"lol's, with blank lines", {spaced}, "", spaced, lines, mark},
        {"lol's, with both", {spaced}, "", with_returns(spaced), lines, mark},
        {"the server's", {}, wide, wide, lines, mark},
        {"the server's, with returns", {}, wide, with_returns(wide), lines, mark},
        {"the server's, with blank lines", {}, spaced, spaced, lines, mark},
        {"the server's, with lines of blanks", {}, blanks, with_returns(blanks), lines, mark},
        {"lol's, with lines of blanks", {blanks}, "", blanks, lines, mark},
        {"the server's, with many empty lines", {}, gap, gap, lines, mark},
        {"lol's, with many empty lines", {gap}, "", with_returns(gap), lines, mark},
        {"blank lines without end in front of one that begins so",
         {indented},
         "",
         far + indented,
         lines,
         mark},
        {"a line that is JSON", {}, listed, listed, lines, mark},
        {"from a line as long as a message on", {wide}, "", longer + wide, lines, ""},
        {"the server's, short", {}, small, small, {"q-1", "z-2"}, mark},
        {"the server's, short, with returns", {}, small, with_returns(small), {"q-1", "z-2"}, mark},
        {"a value in a key of lol's", {one}, "0123", "bad " + one, {"KEY-", "4567"}, "bad " + mark},
        {"a value in a known shape", {}, "1234", "bad " + shape, {"sk-", "efgh"}, "bad " + mark},
        {"a key of lol's in a value", {one}, "<" + one + ">", "<" + one + ">", {"KEY-"}, mark},
        {"over the cut of a line", {}, "", std::string(185, 'x') + " " + shape, {"sk-"}, ""},
        {"over what is let go of it", {letters, one}, "", held, {"KEY-", "56789"}, ""},
        {"three letters and a break", {}, "dev\n", "the device", {mark}, "the device"},
        {"four bytes, a return one of them", {}, "q\r\nz", "bad q\r\nz", {"q", "z"}, "bad " + mark},
        {"the same without the return", {}, "q\r\nz", "bad q\nz", {"q", "z"}, "bad " + mark},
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
    std::string says;
    std::string want;
    for (int i = 1; i <= 6; ++i) {
        says += std::format("{}:{}\n", i, std::string(100'000, 'x'));
        want += i == 1 ? "" : std::format("\n{}:{}", i, std::string(198, 'x'));
    }
    CHECK(last_words(says + "bye\n", false, nullptr)
              .ends_with("; stdout: " + want.substr(want.find('\n', 1) + 1) + "\nbye"));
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
