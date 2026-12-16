#include "lol/app/web_http.hpp"

#include "support/net_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

using lol::app::NetWebHttp;
using lol::net::HttpsClient;
using lol::test::net::AwaitClose;
using lol::test::net::chunk;
using lol::test::net::chunked_head;
using lol::test::net::FakeServer;
using lol::test::net::http_response;
using lol::test::net::Received;
using lol::test::net::run;
using lol::test::net::Script;
using lol::test::net::Send;
using namespace std::chrono_literals;

TEST_CASE("app: web http stops reading once the body passes the request's max_body", "[app]") {
    // The body never ends: only a cap enforced while reading can return before the idle timeout.
    const FakeServer server([](const Received&) {
        return Script{
            Send{chunked_head(200, "text/html")}, Send{chunk(std::string(64, 'x'))}, AwaitClose{}};
    });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    const auto start = std::chrono::steady_clock::now();
    auto res = run(ioc,
                   http.request({.method = "GET",
                                 .url = server.url(),
                                 .headers = {},
                                 .body = {},
                                 .idle_timeout = 10s,
                                 .max_body = 16}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == "response body over 16 bytes");
    CHECK(std::chrono::steady_clock::now() - start < 5s);
}

TEST_CASE("app: web http refuses a declared length over max_body before reading it", "[app]") {
    const FakeServer server(
        [](const Received&) { return Script{Send{http_response(200, std::string(64, 'x'))}}; });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc,
                   http.request({.method = "GET",
                                 .url = server.url(),
                                 .headers = {},
                                 .body = {},
                                 .idle_timeout = 10s,
                                 .max_body = 63}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == "response body over 63 bytes");
}

TEST_CASE("app: web http returns a body at the cap with status and headers", "[app]") {
    const FakeServer server([](const Received&) {
        return Script{Send{http_response(201, "abcd", "X-Test: yes\r\n")}};
    });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc,
                   http.request({.method = "get",
                                 .url = server.url(),
                                 .headers = {},
                                 .body = {},
                                 .idle_timeout = 10s,
                                 .max_body = 4}));
    REQUIRE(res.has_value());
    CHECK(res->status == 201);
    CHECK(res->body == "abcd");
    CHECK(res->header("x-test") == "yes");
}

TEST_CASE("app: web http refuses a method net does not speak", "[app]") {
    HttpsClient client;
    NetWebHttp http(client);
    boost::asio::io_context ioc;
    auto res = run(ioc, http.request({.method = "TRACE", .url = "http://127.0.0.1:1/"}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == "unsupported HTTP method TRACE");
}
