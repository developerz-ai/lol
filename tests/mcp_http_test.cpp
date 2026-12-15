#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/http.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_mcp_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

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

TEST_CASE("mcp http: an HTTP error surfaces with the status and an excerpt", "[tools][mcp]") {
    boost::asio::io_context io;
    FakeHttp http;
    http.replies.push_back(FakeHttp::status(500, "boom"));
    Client client(start_http(http, http_config()));
    const auto hs = lol::test::run(io, client.handshake(Clock::now() + std::chrono::seconds(5)));
    REQUIRE_FALSE(hs);
    CHECK(describe(hs.error()).find("HTTP 500: boom") != std::string::npos);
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
