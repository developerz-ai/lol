// What MCP servers really send: text cut inside an emoji, replies nested deeper than a parser's
// default, half a JSON-RPC message, a crash in the middle of a call, a proxy that says "later".
// Each case here was wrong once; most of them left a call waiting out its whole 300 s.

#include "lol/config/scrub.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/http.hpp"
#include "lol/tools/mcp/ids.hpp"
#include "lol/tools/mcp/jsonrpc.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/mcp/stdio.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using namespace lol::tools;
using namespace lol::tools::mcp;
using lol::test::FakeHttp;
using lol::test::run;
using namespace std::chrono_literals;
using namespace std::string_literals;
namespace json = boost::json;

namespace {

// A server of one shell script: it reads a line (the request, id 1), then does what `then` says.
struct Script {
    boost::asio::io_context io;
    lol::test::TempDir dir;
    std::shared_ptr<Transport> transport;

    explicit Script(std::string_view then, KeyValues env = {}) {
        ServerConfig c;
        c.env = std::move(env);
        c.name = "script";
        c.command = "/bin/sh";
        c.args = {"-c", "read -r request; " + std::string(then)};
        auto t = start_stdio(
            io.get_executor(), c, dir.path(), {.exit_wait = 300ms, .kill_grace = 300ms});
        if (!t) {
            throw std::runtime_error(t.error());
        }
        transport = *t;
    }

    Script(const Script&) = delete;
    Script& operator=(const Script&) = delete;
    Script(Script&&) = delete;
    Script& operator=(Script&&) = delete;

    ~Script() { run(io, transport->close()); }

    std::expected<json::value, RpcError> call(std::chrono::milliseconds within = 3s) {
        return run(io, transport->request("tools/call", nullptr, Clock::now() + within));
    }
};

// What request 1 gets from a server that writes `bytes` and then stays up without another word.
std::expected<json::value, RpcError> answered(std::string_view bytes,
                                              std::chrono::milliseconds within = 3s) {
    const lol::test::TempDir dir;
    const auto file = lol::test::put(dir, "reply", bytes);
    Script s("cat '" + file.string() + "'; sleep 60");
    return s.call(within);
}

// The result of a tools/call that says `text`; `text` is spliced in as it is, escapes included.
std::string says(std::string_view text, std::string_view id = "1") {
    return std::format(R"({{"result":{{"content":[{{"type":"text","text":"{}"}}]}},)"
                       R"("jsonrpc":"2.0","id":{}}})",
                       text,
                       id);
}

std::string nested(int levels) {
    std::string out;
    for (int i = 0; i < levels; ++i) {
        out += R"({"child":)";
    }
    return out + "1" + std::string(static_cast<std::size_t>(levels), '}');
}

std::string text_of(const std::expected<json::value, RpcError>& r) {
    return r ? convert_result(*r).content : "error: " + describe(r.error());
}

ServerConfig remote() {
    ServerConfig c;
    c.name = "remote";
    c.kind = Kind::http;
    c.url = "https://mcp.example.test/mcp";
    return c;
}

json::value init_result() {
    return json::parse(
        R"({"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"r"}})");
}

// An HTTP answer to whatever request came, with this body for the "%ID%" of the request.
FakeHttp::Reply raw(std::string body, std::string type = "application/json") {
    return [body = std::move(body), type = std::move(type)](
               const web::HttpRequest& req) -> std::expected<web::HttpResponse, std::string> {
        web::HttpResponse r;
        r.status = 200;
        r.headers = {{"Content-Type", type}};
        r.body = body;
        const auto id = json::serialize(json::parse(req.body).at("id"));
        if (const auto at = r.body.find("%ID%"); at != std::string::npos) {
            r.body.replace(at, 4, id);
        }
        return r;
    };
}

// The gateway over one HTTP server whose tools/list is `tools`; `then` are its later answers.
struct Http {
    lol::test::ToolHarness h;
    FakeHttp http;
    Manager m;
    Tool tool;

    Http(json::value tools, std::vector<FakeHttp::Reply> then)
        : m(h.io.get_executor(), options(), nullptr, &http), tool(gateway_tool(m, Tier::main)) {
        http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "s1"}}));
        http.replies.push_back(FakeHttp::status(202));
        http.replies.push_back(FakeHttp::json_result(json::object{{"tools", std::move(tools)}}));
        for (auto& reply : then) {
            http.replies.push_back(std::move(reply));
        }
        m.reconcile({remote()});
    }

    Http(const Http&) = delete;
    Http& operator=(const Http&) = delete;
    Http(Http&&) = delete;
    Http& operator=(Http&&) = delete;

    ~Http() { run(h.io, m.shutdown()); }

    static ManagerOptions options() {
        ManagerOptions o;
        o.connect_deadline = 5s;
        o.call_timeout = 5s;
        return o;
    }

    ToolResult call(json::object args = {}) {
        return h.call(tool,
                      {{"action", "call"}, {"server", "remote"}, {"tool", "t"}, {"args", args}});
    }

    std::size_t sent(std::string_view method) const {
        std::size_t n = 0;
        for (const auto& r : http.requests) {
            n += r.body.contains(std::format(R"("method":"{}")", method)) ? 1UZ : 0UZ;
        }
        return n;
    }
};

json::array one_tool() {
    return {json::object{{"name", "t"}, {"inputSchema", json::object{}}}};
}

} // namespace

// ---- a reply that did not parse was a reply that never came ------------------------------------

TEST_CASE("mcp stdio: a reply with text cut inside a character is an answer", "[tools][mcp]") {
    // JavaScript cuts strings by UTF-16 units: `text.slice(0, n)` halves an emoji, and
    // JSON.stringify writes the half as an escape of its own.
    CHECK(text_of(answered(says("cut \\ud83d") + "\n")) == "cut \xEF\xBF\xBD");
    CHECK(text_of(answered(says("\\ude00 cut") + "\n")) == "\xEF\xBF\xBD cut");
    // A server that cuts bytes, or passes a Latin-1 file on.
    CHECK(text_of(answered(says("caf\xE9") + "\n")) == "caf\xEF\xBF\xBD");
}

TEST_CASE("mcp stdio: a reply nested deeper than 32 levels is an answer", "[tools][mcp]") {
    const auto deep = nested(90); // a DOM tree, a syntax tree
    const auto r = answered(
        R"({"jsonrpc":"2.0","id":1,"result":{"content":[],"structuredContent":)" + deep + "}}\n");
    CHECK(text_of(r) == deep);
}

TEST_CASE("mcp: a reply nested over 100 levels deep ends its call at once, and says so",
          "[tools][mcp]") {
    // Reading it recurses per level, on a small stack: refused, never waited for.
    const auto body = [](std::string_view id) {
        return std::format(R"({{"result":{{"note":"\"id\": 7 }}","structuredContent":{}}},)"
                           R"("jsonrpc":"2.0", "id": {}}})",
                           nested(101),
                           id);
    };
    constexpr std::string_view kSaid = "nested over 100 levels deep";
    const auto t0 = Clock::now();
    const auto r = answered(body("1") + "\n", 20s);
    REQUIRE_FALSE(r);
    CHECK(describe(r.error()).contains(kSaid));
    Http f(one_tool(),
           {raw(body("%ID%")),
            raw("data: " + body("%ID%") + "\n\n", "text/event-stream"),
            raw(says("still here", "%ID%"))});
    CHECK(f.call().content.contains(kSaid));
    CHECK(f.call().content.contains(kSaid));
    CHECK(f.call({{"n", 1}}).content == "[mcp remote · t]\nstill here");
    CHECK(Clock::now() - t0 < 10s);
}

TEST_CASE("mcp stdio: a byte order mark before the first message is no part of it",
          "[tools][mcp]") {
    CHECK(text_of(answered("\xEF\xBB\xBF" + says("hi") + "\n")) == "hi");
}

TEST_CASE("mcp http: the same replies over HTTP", "[tools][mcp]") {
    for (const bool sse : {false, true}) {
        CAPTURE(sse);
        const auto over = [sse](std::string body) {
            return sse ? raw("event: message\r\ndata: " + body + "\r\n\r\n", "text/event-stream")
                       : raw(std::move(body));
        };
        Http f(one_tool(),
               {over(says("cut \\ud83d", "%ID%")),
                over(says("caf\xE9", "%ID%")),
                over(R"({"jsonrpc":"2.0","id":%ID%,"result":{"structuredContent":)" + nested(90) +
                     "}}")});
        CHECK(f.call().content == "[mcp remote · t]\ncut \xEF\xBF\xBD");
        CHECK(f.call().content == "[mcp remote · t]\ncaf\xEF\xBF\xBD");
        CHECK(f.call({{"n", 1}}).content == "[mcp remote · t]\n" + nested(90));
    }
}

TEST_CASE("mcp stdio: a malformed reply ends its call at once", "[tools][mcp]") {
    const auto wrong = [](std::string_view message) {
        const auto t0 = Clock::now();
        const auto r = answered(std::string(message) + "\n", 10s);
        REQUIRE_FALSE(r);
        CHECK(r.error().kind != RpcError::Kind::timeout);
        CHECK(Clock::now() - t0 < 5s);
        return describe(r.error());
    };
    CHECK(wrong(R"({"jsonrpc":"2.0","id":1,"error":{"message":"no such row"}})")
              .contains("no such row"));
    CHECK(wrong(R"({"jsonrpc":"2.0","id":1,"error":"no such row"})").contains("no such row"));
    CHECK(wrong(R"({"jsonrpc":"2.0","id":1,"result":null,"error":{"code":-1,"message":"boom"}})")
              .contains("boom"));
    CHECK(wrong(R"({"jsonrpc":"2.0","id":1})").contains("neither a result nor an error"));
    // The server could not read the request, so it knows no id: the one call it can mean.
    CHECK(wrong(R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})")
              .contains("Parse error"));
}

TEST_CASE("mcp stdio: a batch of messages is read message by message", "[tools][mcp]") {
    // Protocol 2025-03-26, which lol speaks: a client must take batches.
    const auto r = answered(R"([{"jsonrpc":"2.0","method":"notifications/message","params":{}},)" +
                            says("hi") + "]\n");
    CHECK(text_of(r) == "hi");
}

TEST_CASE("mcp http: a batch of messages is read message by message", "[tools][mcp]") {
    const auto batch = "[" + says("late", "99") + "," + says("hi", "%ID%") + "]";
    Http f(one_tool(), {raw(batch), raw("data: " + batch + "\n\n", "text/event-stream")});
    CHECK(f.call().content == "[mcp remote · t]\nhi");
    CHECK(f.call().content == "[mcp remote · t]\nhi");
}

TEST_CASE("mcp: an answer whose id is text or a decimal is the call's", "[tools][mcp]") {
    // It was no answer at all, and the call waited out its whole time.
    CHECK(text_of(answered(says("hi", "\"1\"") + "\n")) == "hi");
    CHECK(text_of(answered(says("hi", "1.0") + "\n")) == "hi");
    Http f(one_tool(), {raw(says("hi", "\"%ID%\"")), raw(says("hi", "%ID%.0"))});
    CHECK(f.call().content == "[mcp remote · t]\nhi");
    CHECK(f.call().content == "[mcp remote · t]\nhi");
}

TEST_CASE("mcp: a call whose answer has the id of no request says so", "[tools][mcp]") {
    // "got no answer" sent people to look for a server that hangs.
    const auto wrong = [](std::string_view id) {
        const auto r = answered(says("hi", id) + "\n", 1s);
        REQUIRE_FALSE(r);
        CHECK(r.error().kind == RpcError::Kind::timeout);
        return describe(r.error());
    };
    CHECK(wrong("7") == "timeout: tools/call got no answer; the server sent an answer with id 7, "
                        "which no request had");
    CHECK(wrong("\"tok-s3cr3t\"") == "timeout: tools/call got no answer; the server sent an answer "
                                     "with an id that is no number, which no request had");
    Http f(one_tool(),
           {raw(says("hi", "99")),
            raw("data: " + says("hi", "\"tok-s3cr3t\"") + "\n\n", "text/event-stream")});
    CHECK(
        f.call().content.contains("; the server sent an answer with id 99, which no request had"));
    const auto text = f.call().content;
    CHECK(text.contains("with an id that is no number, which no request had"));
    CHECK_FALSE(text.contains("s3cr3t"));
}

namespace {

// Over HTTP: a server that asks for a ping in the stream of a call, and answers the call only once
// it has the reply.
class PingsFirst final : public web::Http {
public:
    std::vector<json::value> sent; // to it, in order
    bool ponged = false;

    boost::asio::awaitable<std::expected<web::HttpResponse, std::string>>
    request(web::HttpRequest req) override {
        sent.push_back(json::parse(req.body));
        const auto& message = sent.back().as_object();
        if (!message.contains("method")) {
            ponged = message.at("id") == "p1" && message.at("result").is_object();
            co_return FakeHttp::status(202)(req);
        }
        const auto method = std::string(message.at("method").as_string());
        if (method == "initialize") {
            co_return FakeHttp::json_result(init_result())(req);
        }
        if (method == "tools/list") {
            co_return FakeHttp::json_result(json::object{{"tools", one_tool()}})(req);
        }
        if (method != "tools/call") {
            co_return FakeHttp::status(202)(req);
        }
        const auto id = json::serialize(message.at("id"));
        web::HttpResponse r{.status = 200, .headers = {{"Content-Type", "text/event-stream"}}};
        r.body = "data: {\"jsonrpc\":\"2.0\",\"id\":\"p1\",\"method\":\"ping\"}\n\n";
        CHECK_FALSE(req.enough(r.body));
        boost::asio::steady_timer wait(co_await boost::asio::this_coro::executor);
        for (int i = 0; i < 400 && !ponged; ++i) {
            wait.expires_after(5ms);
            const auto waited =
                co_await wait.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
            if (std::get<0>(waited)) {
                break;
            }
        }
        if (!ponged) {
            co_return std::unexpected("closed: no reply to the ping");
        }
        r.body += "data: " + says("done", id) + "\n\n";
        CHECK(req.enough(r.body));
        co_return r;
    }
};

} // namespace

TEST_CASE("mcp http: a ping in the stream of a call is answered while the call waits",
          "[tools][mcp]") {
    lol::test::ToolHarness h;
    PingsFirst http;
    Manager m(h.io.get_executor(), Http::options(), nullptr, &http);
    m.reconcile({remote()});
    const auto r = h.call(gateway_tool(m, Tier::main),
                          {{"action", "call"}, {"server", "remote"}, {"tool", "t"}});
    CHECK(r.content == "[mcp remote · t]\ndone");
    CHECK(http.ponged);
    run(h.io, m.shutdown());
}

TEST_CASE("mcp http: a tool that came after the list was read is found", "[tools][mcp]") {
    // Such a change is announced on a stream lol does not open: the tool was "not on the server".
    const auto tools = [](std::initializer_list<std::string_view> names) {
        json::array all;
        for (const auto name : names) {
            all.push_back(json::object{{"name", name}, {"inputSchema", json::object{}}});
        }
        return FakeHttp::json_result(json::object{{"tools", all}});
    };
    Http f(one_tool(),
           {raw(says("one", "%ID%")),
            tools({"t", "late"}),
            raw(says("two", "%ID%")),
            tools({"t", "late", "later"}),
            tools({"t"})});
    const auto call = [&f](std::string_view tool) {
        return f.h.call(f.tool, {{"action", "call"}, {"server", "remote"}, {"tool", tool}});
    };
    CHECK(call("t").content == "[mcp remote · t]\none");
    CHECK(f.sent("tools/list") == 1);
    CHECK(call("late").content == "[mcp remote · late]\ntwo");
    CHECK(f.sent("tools/list") == 2);
    const auto none = call("nope"); // once: then it is said not to be there
    CHECK(none.is_error);
    CHECK(none.content.contains("no tool `nope` on `remote`"));
    CHECK(f.sent("tools/list") == 3);
    const auto listed = f.h.call(f.tool, {{"server", "remote"}}).content;
    CHECK(listed.contains("remote (ready, 1 tools)"));
    CHECK(f.sent("tools/list") == 4);
}

TEST_CASE("mcp http: a first call for a tool that is not there reads the list once",
          "[tools][mcp]") {
    Http f(one_tool(), {});
    const auto r = f.h.call(f.tool, {{"action", "call"}, {"server", "remote"}, {"tool", "nope"}});
    CHECK(r.is_error);
    CHECK(f.sent("tools/list") == 1);
}

namespace {

// Servers over HTTP that list their tools until `silent`: from then on each question hangs.
class FallsSilent final : public web::Http {
public:
    bool silent = false;
    int waiting = 0; // questions without an answer, and the most there were at once
    int most = 0;

    boost::asio::awaitable<std::expected<web::HttpResponse, std::string>>
    request(web::HttpRequest req) override {
        if (silent) {
            most = std::max(most, ++waiting);
            boost::asio::steady_timer t(co_await boost::asio::this_coro::executor, 30s);
            (void)co_await t.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
            --waiting;
            co_return std::unexpected("request cancelled"); // as net's client: no throw
        }
        if (req.body.contains(R"("method":"initialize")")) {
            co_return FakeHttp::json_result(init_result())(req);
        }
        if (req.body.contains(R"("method":"tools/list")")) {
            co_return FakeHttp::json_result(json::object{{"tools", one_tool()}})(req);
        }
        co_return FakeHttp::status(202)(req);
    }
};

} // namespace

TEST_CASE("mcp http: servers that fell silent are asked for their lists side by side",
          "[tools][mcp]") {
    // One after the other, each with its own 8 s: a list of five took 40 s, past its deadline.
    lol::test::ToolHarness h;
    FallsSilent http;
    auto options = Http::options();
    options.list_wait = 200ms;
    Manager m(h.io.get_executor(), options, nullptr, &http);
    std::vector<ServerConfig> servers;
    std::vector<std::string> ids;
    for (int i = 0; i < 5; ++i) {
        auto& server = servers.emplace_back(remote());
        server.name = ids.emplace_back(std::format("s{}", i));
        server.url = std::format("https://s{}.example.test/mcp", i);
    }
    m.reconcile(std::move(servers));
    REQUIRE(run(h.io, m.list(ids)).size() == 5);
    http.silent = true;
    const auto listed = run(h.io, m.list(ids));
    CHECK(http.most == 5);
    CHECK(http.waiting == 0);
    REQUIRE(listed.size() == 5);
    for (const auto& server : listed) {
        CHECK(server.state == "ready");
        CHECK(server.tools.size() == 1); // the last list it gave
    }
    http.silent = false;
    run(h.io, m.shutdown());
}

// ---- a server that dies ------------------------------------------------------------------------

TEST_CASE("mcp stdio: a call the server dies in says how it died", "[tools][mcp][concurrency]") {
    const auto t0 = Clock::now();
    const auto said = [](std::string_view then) {
        Script s(then);
        const auto r = s.call(20s);
        REQUIRE_FALSE(r);
        CHECK(r.error().kind == RpcError::Kind::transport);
        return describe(r.error());
    };
    const auto crash = said("echo 'panic: index out of range' >&2; exit 3");
    CAPTURE(crash);
    CHECK(crash.contains("exited (3)"));
    CHECK(crash.contains("panic: index out of range"));
    // Some print it on stdout, among their log lines.
    const auto printed = said("echo 'Error: set API_KEY first'; exit 1");
    CAPTURE(printed);
    CHECK(printed.contains("Error: set API_KEY first"));
    // stdout closed, the process alive: not waited for past its exit window.
    CHECK(said("exec >&-; sleep 60").contains("closed its stdout"));
    CHECK(Clock::now() - t0 < 10s);
}

TEST_CASE("mcp stdio: a credential a server prints on stdout is redacted, cut or not",
          "[tools][mcp][concurrency]") {
    // The first stands across the cut of a long line, the second is a line of its own.
    Script s("printf '%0190d' 0; echo \"$SERVICE_TOKEN\"; echo \"$SERVICE_TOKEN\"; exit 1",
             {{"SERVICE_TOKEN", "svc-s3cr3t-5150"}});
    const auto r = s.call(20s);
    REQUIRE_FALSE(r);
    const auto said = describe(r.error());
    CAPTURE(said);
    CHECK(said.contains("0000"));
    CHECK(said.contains(lol::config::kRedacted));
    CHECK_FALSE(said.contains("svc-"));
}

// ---- HTTP --------------------------------------------------------------------------------------

TEST_CASE("mcp http: a server that is busy keeps its session", "[tools][mcp]") {
    for (const int busy : {429, 502, 503, 504}) {
        CAPTURE(busy);
        Http f(one_tool(), {FakeHttp::status(busy), raw(says("done", "%ID%"))});
        const auto refused = f.call();
        CHECK(refused.is_error);
        CHECK(refused.content.contains(std::format("HTTP {}", busy)));
        const auto next = f.call();
        CHECK(next.content == "[mcp remote · t]\ndone");
        CHECK(f.sent("initialize") == 1); // what the session held is still there
        CHECK(lol::test::header_value(f.http.requests.back().headers, "Mcp-Session-Id") == "s1");
    }
}

TEST_CASE("mcp http: a server without the tools method is up, with no tools", "[tools][mcp]") {
    // One that offers prompts or resources only.
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result()));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(raw(R"({"jsonrpc":"2.0","id":%ID%,"error":)"
                               R"({"code":-32601,"message":"Method not found"}})"));
    Client client(start_http(http, remote()));
    const auto hs = run(io, client.handshake(Clock::now() + 5s));
    REQUIRE(hs);
    CHECK(hs->tools.empty());
}

// ---- results -----------------------------------------------------------------------------------

TEST_CASE("mcp client: structured content is shown when the text does not hold it",
          "[tools][mcp]") {
    const auto shown = [](std::string_view result) {
        return convert_result(json::parse(result)).content;
    };
    CHECK(shown(R"({"content":[{"type":"text","text":"Found 2 rows"}],)"
                R"("structuredContent":{"rows":[1,2]}})") == "Found 2 rows\n{\"rows\":[1,2]}");
    // The usual case, the same data as text (keys in another order, or laid out): once.
    CHECK(shown(R"({"content":[{"type":"text","text":"{\n  \"b\": 2,\n  \"a\": 1\n}"}],)"
                R"("structuredContent":{"a":1,"b":2}})") == "{\n  \"b\": 2,\n  \"a\": 1\n}");
    // A plain value in an object made for it, as FastMCP does; a list comes as one text each.
    CHECK(shown(R"({"content":[{"type":"text","text":"42"}],"structuredContent":{"result":42}})") ==
          "42");
    CHECK(shown(R"({"content":[{"type":"text","text":"a"},{"type":"text","text":"b"}],)"
                R"("structuredContent":{"result":["a","b"]}})") == "a\nb");
    CHECK(shown(R"({"content":[{"type":"text","text":"[{\"n\": 1}, {\"n\": 2}]"}],)"
                R"("structuredContent":{"result":[{"n":1},{"n":2}]}})") ==
          R"([{"n": 1}, {"n": 2}])");
    // Some servers name it though they have none.
    CHECK(shown(R"({"content":[{"type":"text","text":"done"}],"structuredContent":null})") ==
          "done");
    // Words about such a value are not the value.
    CHECK(shown(R"({"content":[{"type":"text","text":"2 results"}],)"
                R"("structuredContent":{"result":[{"n":1},{"n":2}]}})") ==
          "2 results\n{\"result\":[{\"n\":1},{\"n\":2}]}");
    CHECK(shown(R"({"content":[{"type":"text","text":"a"},{"type":"text","text":"and more"}],)"
                R"("structuredContent":{"result":["a","b"]}})") ==
          "a\nand more\n{\"result\":[\"a\",\"b\"]}");
}

TEST_CASE("mcp client: no part of a result goes missing without a word", "[tools][mcp]") {
    const auto shown = [](std::string_view result) {
        return convert_result(json::parse(result)).content;
    };
    CHECK(shown(R"({"content":[{"type":"video","data":"aGk="}]})") == "[video omitted]");
    CHECK(shown(R"({"toolResult":{"n":1}})") == R"({"toolResult":{"n":1}})"); // no content at all
    CHECK(shown(R"({"content":[]})").empty());
}

TEST_CASE("mcp call: image/jpg is a JPEG", "[tools][mcp]") {
    // No registered type, and what many servers write.
    Http f(one_tool(),
           {FakeHttp::json_result(json::parse(
               R"({"content":[{"type":"image","data":"aGk=","mimeType":"image/jpg"}]})"))});
    const auto r = f.call();
    INFO(r.content);
    CHECK(lol::test::must(r.image).media_type == "image/jpeg");
}

TEST_CASE("mcp list: a tool that cannot be offered is named with why", "[tools][mcp]") {
    // A null schema is none given, as when it is left out.
    Http f(json::array{json::object{{"name", "t"}, {"inputSchema", nullptr}},
                       json::object{{"name", "broken"}, {"inputSchema", "nope"}}},
           {});
    const auto r = f.h.call(f.tool, {});
    INFO(r.content);
    CHECK(r.content.contains("  t —"));
    CHECK(r.content.contains("broken: inputSchema is not an object"));
}

TEST_CASE("mcp fetch: a deep result is JSON, and a key may hold a dot", "[tools][mcp]") {
    lol::test::ToolHarness h;
    Manager m(h.io.get_executor(), Http::options(), nullptr, nullptr);
    const auto tool = gateway_tool(m, Tier::main);
    const auto at = [&](std::string_view path) {
        return h.call(tool, {{"handle", "r1"}, {"path", path}}).content;
    };
    const auto text = std::format(
        R"({{"deep":{},"files":{{"package.json":{{"size":7}},"a":{{"b":1}},"a.b":2}}}})",
        nested(60));
    REQUIRE(m.keep(h.dir.path(), text));
    CHECK(at("deep.child.child").ends_with(nested(58)));
    CHECK(at("files.package.json.size").ends_with("\n7"));
    CHECK(at("files.a.b").ends_with("\n1")); // the plain reading first
    CHECK(at("files.nope.json").contains("no key `nope`"));
    run(h.io, m.shutdown());
}

// ---- names -------------------------------------------------------------------------------------

TEST_CASE("mcp ids: a server is found by its own name, not by its neighbour's id", "[tools][mcp]") {
    // `db.prod` and `db-prod` have one slug: the first by name keeps it, the other is db_prod_2.
    const std::vector<ServerRef> servers{{.id = "db_prod", .label = "db-prod"},
                                         {.id = "db_prod_2", .label = "db.prod"}};
    CHECK(resolve_server("db.prod", servers) == "db_prod_2");
    CHECK(resolve_server("db-prod", servers) == "db_prod");
    CHECK(resolve_server("db_prod", servers) == "db_prod");
    CHECK(resolve_server("DB.PROD", servers) == "db_prod_2");
}

// ---- any stream at all -------------------------------------------------------------------------

namespace {

// Lines a server may write between its answers, none of which is one.
std::string noise(std::mt19937_64& dice) {
    static const std::vector<std::string> lines{
        "",
        "\r",
        "listening on stdio",
        "{\"level\":\"info\",\"id\":1,\"result\":{}}",
        "{\"jsonrpc\":\"2.0\",\"id\":99,\"result\":{}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"one\",\"result\":{}}",
        "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\",\"params\":{\"progress\":1}}",
        "{\"jsonrpc\":\"2.0\",\"method\":\"ping\",\"id\":\"p\"}",
        "{\"jsonrpc\":\"2.0\",\"id\":",
        "[]",
        "null",
        "\xff\xfe\x00garbage\xc3"s,
        std::string(70'000, 'x'),
    };
    return lines[dice() % lines.size()];
}

// The answer to request 1 arrives whole through any noise, cut anywhere, with any text in it.
void answer_through_noise(std::uint64_t seed, int rounds) {
    std::mt19937_64 dice(seed);
    static const std::vector<std::string> pieces{
        "a", "\\n", "\\\"", "é", "😀", "\\ud83d", "\\ude00x", "\xe9", "\\u0000", "{\\\"id\\\":2}"};
    for (int i = 0; i < rounds; ++i) {
        std::string text;
        for (auto n = dice() % 12; n > 0; --n) {
            text += pieces[dice() % pieces.size()];
        }
        std::string stream;
        for (auto n = dice() % 6; n > 0; --n) {
            stream += noise(dice) + "\n";
        }
        stream += says("<" + text + ">") + "\n";
        for (auto n = dice() % 3; n > 0; --n) {
            stream += noise(dice) + "\n";
        }
        // Three writes of any size.
        const auto a = dice() % (stream.size() + 1);
        const auto b = a + dice() % (stream.size() - a + 1);
        const lol::test::TempDir dir;
        const auto one = lol::test::put(dir, "1", std::string_view(stream).substr(0, a));
        const auto two = lol::test::put(dir, "2", std::string_view(stream).substr(a, b - a));
        const auto three = lol::test::put(dir, "3", std::string_view(stream).substr(b));
        CAPTURE(seed, i, text, a, b);
        Script s(std::format(
            "cat '{}'; cat '{}'; cat '{}'; sleep 60", one.string(), two.string(), three.string()));
        const auto shown = text_of(s.call(10s));
        REQUIRE(shown.starts_with("<"));
        REQUIRE(shown.ends_with(">"));
        REQUIRE(lol::simd::valid_utf8(shown) == shown);
        REQUIRE(s.transport->alive());
    }
}

std::uint64_t seed_of_the_run() {
    const char* given = std::getenv("LOL_MCP_SEED"); // NOLINT(concurrency-mt-unsafe)
    return given != nullptr ? std::stoull(given) : std::random_device{}();
}

} // namespace

TEST_CASE("mcp stdio: an answer comes through whatever a server writes around it",
          "[tools][mcp][concurrency]") {
    answer_through_noise(seed_of_the_run(), 20); // a failure prints its seed: LOL_MCP_SEED=<n>
}

TEST_CASE("mcp stdio: answers through noise, many of them", "[tools][mcp][concurrency][slow]") {
    answer_through_noise(seed_of_the_run(), 60);
}
