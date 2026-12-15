#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/http.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <expected>
#include <string>
#include <string_view>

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

// The gateway's mcp_call, bound to m.
lol::tools::Tool call_tool(Manager& m) {
    for (auto& t : gateway_tools(m, lol::tools::Tier::main)) {
        if (t.name == "mcp_call") {
            return t;
        }
    }
    FAIL("no mcp_call in the gateway");
    return {};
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
    m.start({http_config()});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto tool = call_tool(m);
    const json::object args{{"server", "remote"}, {"tool", "a"}};

    const auto first = h.call(tool, args); // dials (lazily), then the call meets the expiry
    CHECK(first.is_error);
    CHECK(first.content.find("session expired") != std::string::npos);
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

TEST_CASE("mcp_list_tools: a one-line description never splits a UTF-8 character", "[tools][mcp]") {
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
    m.start({http_config()});
    const auto tools = gateway_tools(m, lol::tools::Tier::main);
    const auto list =
        std::ranges::find(tools, std::string("mcp_list_tools"), &lol::tools::Tool::name);
    REQUIRE(list != tools.end());
    const auto r = h.call(*list, json::object{{"server", "remote"}});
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
    m.start({http_config()});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    CHECK(http.requests.empty()); // lazy: nothing sent before the first use
    REQUIRE(lol::test::run(h.io, m.list({})).at(0).state == "ready");
    CHECK(http.requests.back().url == "https://mcp.example.test/mcp");

    auto moved = http_config();
    moved.url = "https://other.example.test/mcp";
    m.reconcile({moved});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto tool = call_tool(m);
    CHECK_FALSE(h.call(tool, json::object{{"server", "remote"}, {"tool", "a"}}).is_error);
    CHECK(http.requests.back().url == "https://other.example.test/mcp");

    lol::test::run(h.io, m.shutdown());
    const auto sent = http.requests.size();
    const auto t0 = std::chrono::steady_clock::now();
    const auto after = h.call(tool, json::object{{"server", "remote"}, {"tool", "a"}});
    CHECK(after.is_error);
    CHECK(after.content.find("shut down") != std::string::npos);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
    CHECK(http.requests.size() == sent);
}

TEST_CASE("mcp manager: an image over the result cap is omitted and said so", "[tools][mcp]") {
    lol::test::ToolHarness h;
    FakeHttp http;
    http.replies.push_back(FakeHttp::json_result(init_result()));
    http.replies.push_back(FakeHttp::status(202));
    http.replies.push_back(FakeHttp::json_result(tools_page("shot")));
    const std::string big(4096, 'A');
    http.replies.push_back(FakeHttp::json_result(json::object{
        {"content",
         json::array{json::object{{"type", "text"}, {"text", "a picture"}},
                     json::object{{"type", "image"}, {"data", big}, {"mimeType", "image/png"}}}}}));
    ManagerOptions o;
    o.connect_deadline = std::chrono::seconds(5);
    o.call_timeout = std::chrono::seconds(5);
    o.result_cap = 1024;
    Manager m(h.io.get_executor(), o, nullptr, &http);
    m.start({http_config()});
    REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
    const auto r = h.call(call_tool(m), json::object{{"server", "remote"}, {"tool", "shot"}});
    CHECK_FALSE(r.image);
    CHECK(r.content.find("a picture") != std::string::npos);
    CHECK(r.content.find("[image omitted: image/png (4096 bytes base64)") != std::string::npos);
    lol::test::run(h.io, m.shutdown());
}

TEST_CASE("mcp_call: text, image and notices share one result budget", "[tools][mcp]") {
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
        m.start({http_config()});
        REQUIRE(lol::test::run_until(h.io, [&m] { return m.settled(); }));
        auto r = h.call(call_tool(m), json::object{{"server", "remote"}, {"tool", "shot"}});
        lol::test::run(h.io, m.shutdown());
        return r;
    };
    SECTION("700 bytes of text and 800 of image do not both fit") {
        const auto r = run_with(json::array{
            json::object{{"type", "text"}, {"text", std::string(700, 't')}},
            json::object{
                {"type", "image"}, {"data", std::string(800, 'A')}, {"mimeType", "image/png"}}});
        CHECK_FALSE(r.image);
        CHECK(r.content.find("[image omitted: image/png (800 bytes base64)") != std::string::npos);
        CHECK(r.content.size() <= 1024);
    }
    SECTION("text and image that fill the cap exactly leave no room for the label") {
        const auto r = run_with(json::array{
            json::object{{"type", "text"}, {"text", std::string(624, 't')}},
            json::object{
                {"type", "image"}, {"data", std::string(400, 'A')}, {"mimeType", "image/png"}}});
        CHECK_FALSE(r.image);
        CHECK(r.content.size() <= 1024);
    }
    SECTION("text that fits, but not with the notice of a dropped image") {
        const auto r = run_with(json::array{
            json::object{{"type", "text"}, {"text", std::string(980, 't')}},
            json::object{
                {"type", "image"}, {"data", std::string(400, 'A')}, {"mimeType", "image/png"}}});
        CHECK_FALSE(r.image);
        CHECK(r.content.find("[image omitted: image/png") != std::string::npos);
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
