#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/http.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::tools::mcp;
using lol::test::FakeHttp;
namespace json = boost::json;

namespace {

ServerConfig http_config() {
    ServerConfig c;
    c.name = "remote";
    c.kind = Kind::http;
    c.url = "https://mcp.example.test/mcp";
    c.headers = {{"Authorization", "Bearer t"}};
    return c;
}

// The gateway, bound to m, for `call` with these arguments.
json::object calling(json::object args) {
    args["action"] = "call";
    return args;
}

json::value init_result() {
    return json::parse(
        R"({"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"r"}})");
}

json::value tools_page(std::string_view name) {
    return json::object{
        {"tools", json::array{json::object{{"name", name}, {"inputSchema", json::object{}}}}}};
}

std::string method_of(const lol::tools::web::HttpRequest& r) {
    const auto v = json::parse(r.body);
    return std::string(v.at("method").as_string());
}

} // namespace

TEST_CASE("mcp http: a server that wants a login says how to give it a token", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::status(401, "unauthorized"));
    auto config = http_config();
    config.headers.clear();
    Client client(start_http(http, config));
    const auto hs = lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
    REQUIRE_FALSE(hs);
    CHECK(describe(hs.error())
              .ends_with("HTTP 401: it wants a login (fix: give it a token, headers: "
                         "{\"Authorization\": \"Bearer "
                         "${TOKEN}\"} in .mcp.json)"));
}

TEST_CASE("mcp http: a call the user stops is told to the server, which stays up", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result()));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("t")));
    http.replies.push_back(FakeHttp::json_result(json::object{}));
    http.replies.push_back(FakeHttp::status(202));
    Client client(start_http(http, http_config()));
    const auto soon = [] { return Clock::now() + std::chrono::seconds(5); };
    REQUIRE(lol::test::run(io, client.handshake(soon())));
    http.delay = std::chrono::milliseconds(50);
    boost::asio::cancellation_signal esc;
    const auto before = http.requests.size();
    boost::asio::co_spawn(io,
                          client.call("t", {}, soon()),
                          boost::asio::bind_cancellation_slot(
                              esc.slot(), [](const std::exception_ptr&, const auto&) {}));
    REQUIRE(lol::test::run_until(io, [&] { return http.requests.size() > before; }));
    esc.emit(boost::asio::cancellation_type::terminal);
    io.restart();
    io.run();
    CHECK(client.transport().alive());
    CHECK(method_of(http.requests.back()) == "notifications/cancelled");
}

TEST_CASE("mcp http: closing waits for no server past its deadline", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "s"}}));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("t")));
    http.replies.push_back(FakeHttp::status(200));
    Client client(start_http(http, http_config()));
    REQUIRE(lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5))));
    http.delay = std::chrono::seconds(4); // it says something now and then: never silent
    const auto start = Clock::now();
    SECTION("its own") {
        lol::test::run(io, client.transport().close(start + std::chrono::milliseconds(50)));
    }
    SECTION("that of a second close, while the first still waits") {
        bool closed = false;
        boost::asio::co_spawn(io, client.transport().close(), [&closed](const std::exception_ptr&) {
            closed = true;
        });
        REQUIRE(lol::test::run_until(io, [&] { return http.requests.back().method == "DELETE"; }));
        lol::test::run(io, client.transport().close(Clock::now()));
        REQUIRE(lol::test::run_until(io, [&] { return closed; }));
    }
    CHECK(http.requests.back().method == "DELETE");
    CHECK(Clock::now() - start < std::chrono::seconds(3));
}

TEST_CASE("mcp http: a credential echoed by the server never reaches a diagnostic",
          "[tools][mcp]") {
    constexpr std::string_view kToken = "tok-s3cr3t-4242";
    const auto secret_config = [] {
        auto c = http_config();
        c.url = "https://example.com/mcp?key=qk-s3cr3t-77";
        c.headers = {{"Authorization", "Bearer tok-s3cr3t-4242"}};
        return c;
    };
    SECTION("an HTTP error whose body echoes the token") {
        boost::asio::io_context io;
        FakeHttp http;
        http.replies.push_back(
            FakeHttp::status(500, "bad credentials: Bearer tok-s3cr3t-4242 key=qk-s3cr3t-77"));
        Client client(start_http(http, secret_config()));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        REQUIRE_FALSE(hs);
        const auto said = describe(hs.error()) + client.transport().diagnostics();
        CHECK(said.find("HTTP 500") != std::string::npos);
        CHECK(said.find(kToken) == std::string::npos);
        CHECK(said.find("qk-s3cr3t-77") == std::string::npos);
        CHECK(said.find("bad credentials") == std::string::npos); // the body is never shown
    }
    SECTION("a transport error whose text carries the URL and token") {
        boost::asio::io_context io;
        FakeHttp http;
        http.replies.push_back([](const lol::tools::web::HttpRequest&)
                                   -> std::expected<lol::tools::web::HttpResponse, std::string> {
            return std::unexpected(std::string(
                "connect https://example.com/mcp?key=qk-s3cr3t-77 with tok-s3cr3t-4242 failed"));
        });
        Client client(start_http(http, secret_config()));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        REQUIRE_FALSE(hs);
        const auto said = describe(hs.error()) + client.transport().diagnostics();
        CHECK(said.find("[redacted]") != std::string::npos);
        CHECK(said.find(kToken) == std::string::npos);
        CHECK(said.find("qk-s3cr3t-77") == std::string::npos);
    }
    SECTION("a JSON-RPC error whose message echoes the token") {
        boost::asio::io_context io;
        FakeHttp http;
        http.replies.push_back([](const lol::tools::web::HttpRequest& req)
                                   -> std::expected<lol::tools::web::HttpResponse, std::string> {
            const auto sent = boost::json::parse(req.body);
            lol::tools::web::HttpResponse r;
            r.status = 200;
            r.headers = {{"Content-Type", "application/json"}};
            r.body = boost::json::serialize(boost::json::object{
                {"jsonrpc", "2.0"},
                {"id", sent.at("id")},
                {"error",
                 {{"code", -32000}, {"message", "token tok-s3cr3t-4242 is not allowed"}}}});
            return r;
        });
        Client client(start_http(http, secret_config()));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        REQUIRE_FALSE(hs);
        const auto said = describe(hs.error()) + client.transport().diagnostics();
        CHECK(said.find("server error -32000") != std::string::npos);
        CHECK(said.find("initialize") != std::string::npos);
        CHECK(said.find("is not allowed") == std::string::npos); // remote text never forwarded
        CHECK(said.find(kToken) == std::string::npos);
    }
}

TEST_CASE("mcp http: a token in the URL path never reaches an error or diagnostic",
          "[tools][mcp]") {
    auto c = http_config();
    c.url = "https://example.com/mcp/pathtok-9a8b7c/sse";
    SECTION("HTTP 500") {
        boost::asio::io_context io;
        FakeHttp http;
        http.replies.push_back(FakeHttp::status(500, "boom"));
        Client client(start_http(http, c));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        REQUIRE_FALSE(hs);
        const auto said = describe(hs.error()) + client.transport().diagnostics();
        CHECK(said.find("HTTP 500") != std::string::npos);
        CHECK(said.find("remote (https://example.com)") != std::string::npos);
        CHECK(said.find("pathtok-9a8b7c") == std::string::npos);
    }
    SECTION("a transport error quoting the URL") {
        boost::asio::io_context io;
        FakeHttp http;
        http.replies.push_back([](const lol::tools::web::HttpRequest& req)
                                   -> std::expected<lol::tools::web::HttpResponse, std::string> {
            return std::unexpected("connect " + req.url + " failed");
        });
        Client client(start_http(http, c));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        REQUIRE_FALSE(hs);
        const auto said = describe(hs.error()) + client.transport().diagnostics();
        CHECK(said.find("pathtok-9a8b7c") == std::string::npos);
    }
}

TEST_CASE("mcp http: a short token echoed in a JSON-RPC error is not forwarded", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back([](const lol::tools::web::HttpRequest& req)
                               -> std::expected<lol::tools::web::HttpResponse, std::string> {
        const auto sent = boost::json::parse(req.body);
        lol::tools::web::HttpResponse r;
        r.status = 200;
        r.headers = {{"Content-Type", "application/json"}};
        r.body = boost::json::serialize(
            boost::json::object{{"jsonrpc", "2.0"},
                                {"id", sent.at("id")},
                                {"error", {{"code", -32001}, {"message", "bad token xyz"}}}});
        return r;
    });
    auto c = http_config();
    c.headers = {{"Authorization", "Bearer xyz"}}; // too short to redact by value
    Client client(start_http(http, c));
    const auto hs = lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
    REQUIRE_FALSE(hs);
    const auto said = describe(hs.error()) + client.transport().diagnostics();
    CHECK(said.find("server error -32001") != std::string::npos);
    CHECK(said.find("xyz") == std::string::npos);
}

TEST_CASE("mcp http: that a call's arguments are wrong is told, not in the server's words",
          "[tools][mcp]") {
    // In lol's words: the server's can hold a token in a shape no redaction knows, here a part of
    // the URL's path.
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back([](const lol::tools::web::HttpRequest& req)
                               -> std::expected<lol::tools::web::HttpResponse, std::string> {
        const auto sent = boost::json::parse(req.body);
        lol::tools::web::HttpResponse r;
        r.status = 200;
        r.headers = {{"Content-Type", "application/json"}};
        r.body = boost::json::serialize(boost::json::object{
            {"jsonrpc", "2.0"},
            {"id", sent.at("id")},
            {"error",
             {{"code", -32602},
              {"message",
               "Invalid arguments for tool get_issue: owner is required, not pathtok-9a8b7c"}}}});
        return r;
    });
    auto c = http_config();
    c.url = "https://example.com/mcp/pathtok-9a8b7c/sse";
    c.headers = {};
    Client client(start_http(http, c));
    const auto got =
        lol::test::run(io, client.call("get_issue", {}, Clock::now() + std::chrono::seconds(5)));
    REQUIRE_FALSE(got);
    CHECK(
        describe(got.error()) ==
        "server error -32602: tools/call: the server refused the arguments, compare them with the "
        "tool's schema");
}

TEST_CASE("mcp http: an HTTP error surfaces with its status, never its body", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::status(500, "boom"));
    Client client(start_http(http, http_config()));
    const auto hs = lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
    REQUIRE_FALSE(hs);
    CHECK(describe(hs.error()).find("HTTP 500") != std::string::npos);
    CHECK(describe(hs.error()).find("boom") == std::string::npos);
}

TEST_CASE("mcp http: handshake over JSON and SSE bodies echoes the session id", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "sess-1"}}));
    http.replies.push_back(FakeHttp::status(202)); // notifications/initialized
    http.replies.push_back(FakeHttp::json_result(tools_page("a"), {}, true)); // SSE body
    Client client(start_http(http, http_config()));
    const auto hs = lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
    REQUIRE(hs);
    REQUIRE(hs->tools.size() == 1);
    CHECK(hs->tools[0].name == "a");
    REQUIRE(http.requests.size() == 3);
    CHECK(method_of(http.requests[0]) == "initialize");
    CHECK(lol::test::header_value(http.requests[0].headers, "Accept") ==
          "application/json, text/event-stream");
    CHECK(lol::test::header_value(http.requests[0].headers, "Authorization") == "Bearer t");
    CHECK(lol::test::header_value(http.requests[0].headers, "Mcp-Session-Id").empty());
    CHECK(lol::test::header_value(http.requests[1].headers, "Mcp-Session-Id") == "sess-1");
    CHECK(lol::test::header_value(http.requests[2].headers, "Mcp-Session-Id") == "sess-1");
}

TEST_CASE("mcp http: an event stream is read with a byte order mark and any line end",
          "[tools][mcp]") {
    // The first event was lost, and with it the answer to initialize.
    const std::vector<std::string> both{"{\"a\":\n1}", "two"};
    for (const std::string_view end : {"\n", "\r\n", "\r"}) {
        for (const std::string_view mark : {"", "\xEF\xBB\xBF"}) {
            std::string body(mark);
            for (const std::string_view line :
                 {"data: {\"a\":", "data: 1}", "", ": comment", "", "data: two", ""}) {
                body.append(line).append(end);
            }
            CAPTURE(body);
            CHECK(sse_data(body) == both);
        }
    }
    // As large as a body may be: nothing is dropped for its size.
    const std::string large(17UZ * 1024 * 1024, 'x');
    const auto whole = sse_data("data: " + large + "\n\n");
    REQUIRE(whole.size() == 1);
    CHECK(whole.front().size() == large.size());
}

TEST_CASE("mcp http: an expired session re-initializes once and retries the list", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "old"}}));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("a")));
    Client client(start_http(http, http_config()));
    REQUIRE(lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5))));

    http.replies.push_back(FakeHttp::status(404)); // the server restarted and forgot the session
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "new"}}));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("b")));
    const auto listed =
        lol::test::run(io, client.list_tools(Clock::now() + std::chrono::seconds(5)));
    REQUIRE(listed);
    CHECK(listed->tools[0].name == "b");
    REQUIRE(http.requests.size() == 7);
    CHECK(lol::test::header_value(http.requests[4].headers, "Mcp-Session-Id").empty());
    CHECK(lol::test::header_value(http.requests[6].headers, "Mcp-Session-Id") == "new");
}

TEST_CASE("mcp http: a tools/call is never retried after a session expiry", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "s"}}));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("a")));
    Client client(start_http(http, http_config()));
    REQUIRE(lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5))));
    http.replies.push_back(FakeHttp::status(404));
    const auto r = lol::test::run(io, client.call("a", {}, Clock::now() + std::chrono::seconds(5)));
    REQUIRE_FALSE(r);
    CHECK(r.error().kind == RpcError::Kind::session_expired);
    CHECK(http.requests.size() == 4); // exactly one call request
}

TEST_CASE("mcp http: after a session expiry the next call opens a new session; none is replayed",
          "[tools][mcp]") {
    lol::test::ToolHarness h;
    FakeHttp http;
    const json::value ok_result =
        json::object{{"content", json::array{json::object{{"type", "text"}, {"text", "done"}}}}};
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "s1"}}));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("a")));
    http.replies.push_back(FakeHttp::status(404)); // the first call: the session is gone
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "s2"}}));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("a")));
    http.replies.push_back(FakeHttp::json_result(ok_result)); // the second call
    ManagerOptions o;
    o.connect_deadline = std::chrono::seconds(5);
    o.call_timeout = std::chrono::seconds(5);
    Manager m(h.io.get_executor(), o, nullptr, &http);
    m.reconcile({http_config()});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto tool = gateway_tool(m, lol::tools::Tier::main);
    const auto args = calling({{"server", "remote"}, {"tool", "a"}});

    const auto first = h.call(tool, args); // dials (lazily), then the call meets the expiry
    CHECK(first.is_error);
    CHECK(first.content.find("session expired") != std::string::npos);
    CHECK(first.content.find("the next call opens a new one") != std::string::npos);
    const auto second = h.call(tool, args);
    INFO(second.content);
    CHECK_FALSE(second.is_error);
    CHECK(second.content == "[mcp remote · a]\ndone");
    std::size_t calls = 0;
    for (const auto& r : http.requests) {
        calls += r.body.find("tools/call") != std::string::npos ? 1UZ : 0UZ;
    }
    CHECK(calls == 2); // one per explicit call: the expired one is not replayed
    CHECK(lol::test::header_value(http.requests.back().headers, "Mcp-Session-Id") == "s2");
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp http: a malformed tools/list page fails the handshake, never a partial catalog",
          "[tools][mcp]") {
    boost::asio::io_context io;
    for (const auto* page : {R"({"nextCursor": null})", R"({"tools": [], "nextCursor": 7})"}) {
        FakeHttp http;
        http.replies.push_back(FakeHttp::json_result(init_result()));
        http.replies.push_back(FakeHttp::status(202));
        http.replies.push_back(FakeHttp::json_result(json::parse(page)));
        Client client(start_http(http, http_config()));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        INFO(page);
        REQUIRE_FALSE(hs);
        CHECK(describe(hs.error()).find("tools/list") != std::string::npos);
    }
}

TEST_CASE("mcp http: an initialize result without a protocolVersion ends the handshake",
          "[tools][mcp]") {
    boost::asio::io_context io;
    for (const auto* result : {"null", R"({"capabilities":{},"serverInfo":{"name":"r"}})"}) {
        CAPTURE(result);
        FakeHttp http;
        http.replies.push_back(FakeHttp::json_result(json::parse(result)));
        Client client(start_http(http, http_config()));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        REQUIRE_FALSE(hs);
        CHECK(describe(hs.error()).find("no protocolVersion") != std::string::npos);
        CHECK(http.requests.size() == 1); // no notifications/initialized
    }
}

TEST_CASE("mcp http: an unsupported protocol version ends the handshake; a supported one is sent",
          "[tools][mcp]") {
    boost::asio::io_context io;
    {
        FakeHttp http;
        http.replies.push_back(FakeHttp::json_result(json::parse(
            R"({"protocolVersion":"1999-01-01","capabilities":{},"serverInfo":{"name":"r"}})")));
        Client client(start_http(http, http_config()));
        const auto hs =
            lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
        REQUIRE_FALSE(hs);
        CHECK(describe(hs.error()).find("1999-01-01") != std::string::npos);
        CHECK(http.requests.size() == 1); // no notifications/initialized after a refusal
    }
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(json::parse(
        R"({"protocolVersion":"2025-03-26","capabilities":{},"serverInfo":{"name":"r"}})")));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("a")));
    Client client(start_http(http, http_config()));
    REQUIRE(lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5))));
    CHECK(lol::test::header_value(http.requests[0].headers, "MCP-Protocol-Version") ==
          "2025-06-18");
    CHECK(lol::test::header_value(http.requests[1].headers, "MCP-Protocol-Version") ==
          "2025-03-26");
    CHECK(lol::test::header_value(http.requests[2].headers, "MCP-Protocol-Version") ==
          "2025-03-26");
}

TEST_CASE("mcp http: diagnostics name the endpoint without query, userinfo or fragment",
          "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::status(500, "boom"));
    auto c = http_config();
    c.url = "https://user:pw@example.com/mcp?token=s3cr3t#frag";
    Client client(start_http(http, c));
    const auto hs = lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
    REQUIRE_FALSE(hs);
    const auto said = describe(hs.error()) + client.transport().diagnostics();
    CHECK(said.find("remote (https://example.com)") != std::string::npos);
    CHECK(said.find("/mcp") == std::string::npos);
    CHECK(said.find("s3cr3t") == std::string::npos);
    CHECK(said.find("pw@") == std::string::npos);
    CHECK(said.find("frag") == std::string::npos);
}

TEST_CASE("mcp list: a one-line description never splits a UTF-8 character", "[tools][mcp]") {
    lol::test::ToolHarness h;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result()));
    http.replies.push_back(FakeHttp::status(202));
    const auto desc = std::string(119, 'a') + "\xC3\xA9 and more";
    http.replies.push_back(FakeHttp::json_result(json::object{
        {"tools",
         json::array{json::object{
             {"name", "t"}, {"description", desc}, {"inputSchema", json::object{}}}}}}));
    ManagerOptions o;
    o.connect_deadline = std::chrono::seconds(5);
    Manager m(h.io.get_executor(), o, nullptr, &http);
    m.reconcile({http_config()});
    const auto r =
        h.call(gateway_tool(m, lol::tools::Tier::main), json::object{{"server", "remote"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.find(std::string(119, 'a') + "…") != std::string::npos);
    CHECK(r.content.find("\xC3…") == std::string::npos);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp http: a notification past its deadline is not sent", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    auto t = start_http(http, http_config());
    const auto r = lol::test::run(
        io,
        t->notify("notifications/initialized", nullptr, Clock::now() - std::chrono::seconds(1)));
    REQUIRE_FALSE(r);
    CHECK(r.error().kind == RpcError::Kind::timeout);
    CHECK(http.requests.empty());
}

TEST_CASE("mcp manager: a reconfigured server is dialled at its new address; after shutdown "
          "calls fail at once",
          "[tools][mcp]") {
    lol::test::ToolHarness h;
    FakeHttp http;
    for (int i = 0; i < 2; ++i) {
        http.replies.push_back(FakeHttp::json_result(init_result()));
        http.replies.push_back(FakeHttp::status(202));
        http.replies.push_back(FakeHttp::json_result(tools_page("a")));
    }
    http.replies.push_back(FakeHttp::json_result(
        json::object{{"content", json::array{json::object{{"type", "text"}, {"text", "x"}}}}}));
    ManagerOptions o;
    o.connect_deadline = std::chrono::seconds(5);
    Manager m(h.io.get_executor(), o, nullptr, &http);
    m.reconcile({http_config()});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(http.requests.empty()); // lazy: nothing sent before the first use
    REQUIRE(lol::test::run(h.io, m.list({})).at(0).state == "ready");
    CHECK(http.requests.back().url == "https://mcp.example.test/mcp");

    auto moved = http_config();
    moved.url = "https://other.example.test/mcp";
    m.reconcile({moved});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto tool = gateway_tool(m, lol::tools::Tier::main);
    CHECK_FALSE(h.call(tool, calling({{"server", "remote"}, {"tool", "a"}})).is_error);
    CHECK(http.requests.back().url == "https://other.example.test/mcp");

    lol::test::run(h.io, m.shutdown());
    const auto sent = http.requests.size();
    const auto t0 = std::chrono::steady_clock::now();
    const auto after = h.call(tool, calling({{"server", "remote"}, {"tool", "a"}}));
    CHECK(after.is_error);
    CHECK(after.content.find("shut down") != std::string::npos);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK(http.requests.size() == sent);
}

namespace {

// One call of `shot` on a fake HTTP server answering `content`, with the caps given.
lol::tools::ToolResult shot_with(lol::test::ToolHarness& h,
                                 json::array content,
                                 std::size_t result_cap,
                                 std::size_t image_cap) {
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result()));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("shot")));
    http.replies.push_back(FakeHttp::json_result(json::object{{"content", std::move(content)}}));
    ManagerOptions o;
    o.connect_deadline = std::chrono::seconds(5);
    o.call_timeout = std::chrono::seconds(5);
    o.result_cap = result_cap;
    o.image_cap = image_cap;
    Manager m(h.io.get_executor(), o, nullptr, &http);
    m.reconcile({http_config()});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    auto r = h.call(gateway_tool(m, lol::tools::Tier::main),
                    calling({{"server", "remote"}, {"tool", "shot"}}));
    lol::test::run(h.io, m.shutdown());
    return r;
}

json::object picture(std::string data, std::string_view mime = "image/png") {
    return json::object{{"type", "image"}, {"data", std::move(data)}, {"mimeType", mime}};
}

// The saved file a "[image … saved to <path>; …]" note names.
std::filesystem::path saved_picture(std::string_view content) {
    const auto at = content.find("saved to ");
    if (at == std::string_view::npos) {
        return {};
    }
    const auto from = at + 9;
    return std::string(content.substr(from, content.find(';', from) - from));
}

} // namespace

TEST_CASE("mcp call: a screenshot has its own cap, apart from the text's", "[tools][mcp]") {
    // A 213 KB screenshot under the default 50 KB text cap: the model sees it.
    lol::test::ToolHarness h;
    const auto r = shot_with(h,
                             json::array{json::object{{"type", "text"}, {"text", "a picture"}},
                                         picture(std::string(213UZ * 1024, 'A'))},
                             50UZ * 1024,
                             5UZ * 1024 * 1024);
    CHECK(lol::test::must(r.image).base64.size() == 213UZ * 1024);
    CHECK(r.content.find("a picture") != std::string::npos);
}

TEST_CASE("mcp call: a picture over its cap is saved and named, never lost", "[tools][mcp]") {
    lol::test::ToolHarness h;
    const auto r = shot_with(h, json::array{picture(std::string(4096, 'A'))}, 1024, 1000);
    CHECK_FALSE(r.image);
    INFO(r.content);
    CHECK(
        r.content.find("[image image/png (3072 bytes) over the 1000-byte picture cap, saved to ") !=
        std::string::npos);
    const auto file = saved_picture(r.content);
    REQUIRE(std::filesystem::exists(file));
    CHECK(std::filesystem::file_size(file) == 3072);
    CHECK(file.extension() == ".png");
}

TEST_CASE("mcp call: every picture of a result reaches the model or a named file", "[tools][mcp]") {
    lol::test::ToolHarness h;
    const auto r = shot_with(
        h,
        json::array{picture(std::string(400, 'A')), picture(std::string(800, 'B'), "image/jpeg")},
        1024,
        5UZ * 1024 * 1024);
    CHECK(lol::test::must(r.image).base64.size() == 400);
    INFO(r.content);
    CHECK(r.content.find("[image image/jpeg (600 bytes) is picture 2 of this result, saved to ") !=
          std::string::npos);
    const auto file = saved_picture(r.content);
    REQUIRE(std::filesystem::exists(file));
    CHECK(file.extension() == ".jpg");
}

TEST_CASE("mcp call: a later picture under the same call id leaves an earlier one's file alone",
          "[tools][mcp]") {
    lol::test::ToolHarness h;
    const auto shot = [&h](char of) {
        h.calls = 0; // the provider numbers the calls of each reply anew
        return saved_picture(
            shot_with(h, json::array{picture(std::string(4096, of))}, 1024, 1000).content);
    };
    const auto before = shot('A');
    const auto after = shot('B');
    CHECK(before != after);
    const auto bytes = lol::tools::read_file(before).value_or("");
    CHECK(bytes.size() == 3072);
    CHECK(bytes.find_first_not_of('\0') == std::string::npos); // an 'A' is six zero bits
    CHECK(after.extension() == ".png");
}

TEST_CASE("mcp call: only picture types a model takes, with valid base64, go on", "[tools][mcp]") {
    lol::test::ToolHarness h;
    SECTION("svg") {
        const auto r = shot_with(
            h, json::array{picture("PHN2Zz48L3N2Zz4=", "image/svg+xml")}, 1024, 1024UZ * 1024);
        CHECK_FALSE(r.image);
        CHECK(r.content.find("[image omitted: image/svg+xml is not a type models take (png, jpeg, "
                             "gif, webp)]") != std::string::npos);
    }
    SECTION("broken base64") {
        const auto r = shot_with(h, json::array{picture("not base64!")}, 1024, 1024UZ * 1024);
        CHECK_FALSE(r.image);
        CHECK(r.content.find("[image omitted: image/png data is not valid base64]") !=
              std::string::npos);
    }
}

TEST_CASE("mcp call: text and notices share one result budget", "[tools][mcp]") {
    const auto run_with = [](json::array content) {
        lol::test::ToolHarness h;
        FakeHttp http;
        http.replies.push_back(FakeHttp::json_result(init_result()));
        http.replies.push_back(FakeHttp::status(202));
        http.replies.push_back(FakeHttp::json_result(tools_page("shot")));
        http.replies.push_back(
            FakeHttp::json_result(json::object{{"content", std::move(content)}}));
        ManagerOptions o;
        o.connect_deadline = std::chrono::seconds(5);
        o.call_timeout = std::chrono::seconds(5);
        o.result_cap = 1024;
        Manager m(h.io.get_executor(), o, nullptr, &http);
        m.reconcile({http_config()});
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        auto r = h.call(gateway_tool(m, lol::tools::Tier::main),
                        calling({{"server", "remote"}, {"tool", "shot"}}));
        lol::test::run(h.io, m.shutdown());
        return r;
    };
    SECTION("700 bytes of text and 800 of image: the picture has its own cap") {
        const auto r = run_with(json::array{
            json::object{{"type", "text"}, {"text", std::string(700, 't')}},
            json::object{
                {"type", "image"}, {"data", std::string(800, 'A')}, {"mimeType", "image/png"}}});
        CHECK(r.image);
        CHECK(r.content.size() <= 1024);
    }
    SECTION("text over the cap goes under a handle, the picture still goes on") {
        const auto r = run_with(json::array{
            json::object{{"type", "text"}, {"text", std::string(1100, 't')}},
            json::object{
                {"type", "image"}, {"data", std::string(400, 'A')}, {"mimeType", "image/png"}}});
        CHECK(r.image);
        CHECK(r.content.find("result kept as r1") != std::string::npos); // all of it, by handle
        CHECK(r.content.size() <= 1024);
    }
    SECTION("a result that is one huge key keeps its outline short") {
        const auto r = run_with(json::array{
            json::object{{"type", "text"}, {"text", "{\"" + std::string(60'000, 'k') + "\": 1}"}}});
        CHECK(r.content.find("result kept as") != std::string::npos);
        CHECK(r.content.size() <= 1024);
    }
    SECTION("a long text with its spill notice stays within the cap") {
        const auto r = run_with(
            json::array{json::object{{"type", "text"}, {"text", std::string(50'000, 'x')}}});
        CHECK(r.content.find("result kept as") != std::string::npos);
        CHECK(r.content.size() <= 1024);
    }
}

TEST_CASE("mcp http: close sends DELETE for the session", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result(), {{"Mcp-Session-Id", "s"}}));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("a")));
    http.replies.push_back(FakeHttp::status(200));
    Client client(start_http(http, http_config()));
    REQUIRE(lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5))));
    lol::test::run(io, client.transport().close());
    REQUIRE(http.requests.size() == 4);
    CHECK(http.requests[3].method == "DELETE");
    CHECK(lol::test::header_value(http.requests[3].headers, "Mcp-Session-Id") == "s");
}
