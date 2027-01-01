#include "lol/app/web_http.hpp"
#include "lol/tools/mcp/http.hpp"
#include "lol/tools/web/chrome.hpp"
#include "lol/tools/web/fetch.hpp"

#include "support/compress.hpp"
#include "support/net_fakes.hpp"
#include "support/temp_dir.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <vector>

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

TEST_CASE(
    "app: a page ends where its server closes TLS without a word, a protocol's reply does not",
    "[app]") {
    const auto ca = lol::test::net::TestCa::generate();
    const FakeServer server(
        [](const Received&) {
            return Script{Send{"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<p>all of it"},
                          lol::test::net::Close{}};
        },
        &ca);
    const lol::test::TempDir dir;
    boost::asio::io_context ioc;
    HttpsClient client({.ca_file = ca.write_ca(dir.path())});
    const auto ask = [&](NetWebHttp http) {
        return run(ioc,
                   http.request({.method = "GET",
                                 .url = server.url(),
                                 .headers = {},
                                 .body = {},
                                 .idle_timeout = 10s,
                                 .max_body = 1024}));
    };
    const auto page = ask(NetWebHttp(client, /*pages=*/true));
    REQUIRE(page.has_value());
    CHECK(page->body == "<p>all of it");
    CHECK(page->maybe_cut); // for a file to keep it would not do: whoever asked has to know
    CHECK_FALSE(ask(NetWebHttp(client)).has_value());
}

TEST_CASE("app: a body whose end was said is not one that may have been cut", "[app]") {
    const auto ca = lol::test::net::TestCa::generate();
    const auto* const head = GENERATE("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\n",
                                      "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n");
    const bool tls = std::string_view(head).contains("Length"); // without TLS a close says it
    const FakeServer server(
        [head](const Received&) {
            return Script{Send{head + std::string("all")}, lol::test::net::Close{}};
        },
        tls ? &ca : nullptr);
    const lol::test::TempDir dir;
    boost::asio::io_context ioc;
    HttpsClient client({.ca_file = ca.write_ca(dir.path())});
    NetWebHttp http(client, /*pages=*/true);
    const auto page = run(ioc,
                          http.request({.method = "GET",
                                        .url = server.url(),
                                        .headers = {},
                                        .body = {},
                                        .idle_timeout = 10s,
                                        .max_body = 1024}));
    REQUIRE(page.has_value());
    CHECK(page->body == "all");
    CHECK_FALSE(page->maybe_cut);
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

namespace {

std::string page(std::size_t n) {
    std::string out = "<html><title>T</title><body>";
    while (out.size() < n) {
        out += "<p>the quick brown fox jumps over the lazy dog</p>";
    }
    return out + "</body></html>";
}

// A chunked response with `body` cut into `piece`-byte chunks, each its own write.
Script encoded(std::string_view body, std::string_view encoding, std::size_t piece) {
    Script script{Send{std::format("HTTP/1.1 200 X\r\nContent-Type: text/html\r\nContent-Encoding: "
                                   "{}\r\nTransfer-Encoding: chunked\r\n\r\n",
                                   encoding)}};
    for (std::size_t at = 0; at < body.size(); at += piece) {
        script.emplace_back(Send{chunk(body.substr(at, piece))});
    }
    script.emplace_back(Send{chunk({})});
    return script;
}

lol::tools::web::HttpRequest get(const FakeServer& server, std::size_t max_body = 1UZ << 20U) {
    return {.method = "GET",
            .url = server.url(),
            .headers = lol::tools::web::chrome_headers(),
            .body = {},
            .idle_timeout = 10s,
            .max_body = max_body};
}

} // namespace

TEST_CASE("web http: a gzip body is decoded when the server answers our Accept-Encoding",
          "[app][web]") {
    const auto html = page(20'000);
    const FakeServer server([&html](const Received& r) {
        const auto accept = r.header("Accept-Encoding").value_or("");
        if (accept.find("gzip") == std::string::npos) {
            return Script{Send{http_response(406, "ask for gzip")}};
        }
        return encoded(lol::test::gzip(html), "gzip", 7);
    });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc, http.request(get(server)));
    REQUIRE(res.has_value());
    CHECK(res->status == 200);
    CHECK(res->body == html);
    CHECK(res->header("content-encoding").empty()); // the body is no longer encoded
}

TEST_CASE("web http: deflate is decoded, zlib-wrapped or raw", "[app][web]") {
    const auto html = page(5'000);
    const bool wrapped = GENERATE(true, false);
    const FakeServer server([&](const Received&) {
        return encoded(
            wrapped ? lol::test::zlib_wrap(html) : lol::test::deflate_raw(html), "deflate", 1000);
    });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc, http.request(get(server)));
    REQUIRE(res.has_value());
    CHECK(res->body == html);
}

TEST_CASE("web http: a decoded body past max_body is refused while it inflates", "[app][web]") {
    const std::string bomb(4UZ << 20U, 'a'); // 4 MB of one byte: a few KB on the wire
    const auto gz = lol::test::gzip(bomb);
    REQUIRE(gz.size() < 64UZ * 1024);
    const FakeServer server([&gz](const Received&) { return encoded(gz, "gzip", 4096); });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc, http.request(get(server, 64UZ * 1024)));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == "response body over 65536 bytes");
}

TEST_CASE("web http: an answer that never has a body is not judged by what a GET would bring",
          "[app][web]") {
    const bool head = GENERATE(true, false);
    const FakeServer server([head](const Received&) {
        return Script{Send{std::format("HTTP/1.1 {}\r\nContent-Encoding: br\r\n"
                                       "Content-Length: 99999999\r\nETag: \"v1\"\r\n\r\n",
                                       head ? "200 OK" : "304 Not Modified")}};
    });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto request = get(server);
    request.method = head ? "HEAD" : "GET";
    const auto res = run(ioc, http.request(std::move(request)));
    REQUIRE(res.has_value());
    CHECK(res->status == (head ? 200 : 304));
    CHECK(res->body.empty());
    CHECK(res->header("etag") == "\"v1\"");
}

TEST_CASE("web http: an encoding lol did not ask for is an error that names it", "[app][web]") {
    const FakeServer server([](const Received&) { return encoded("\x0b\x02\x80", "br", 64); });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc, http.request(get(server)));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == "unsupported Content-Encoding \"br\" (lol decodes gzip and deflate)");
}

TEST_CASE("web http: codings on lines of their own are one list", "[app][web]") {
    const auto html = page(5'000);
    const bool layered = GENERATE(true, false);
    const FakeServer server([&](const Received&) {
        const auto once = lol::test::gzip(html);
        return encoded(layered ? lol::test::gzip(once) : once,
                       layered ? "gzip\r\nContent-Encoding: gzip"
                               : "identity\r\nContent-Encoding: gzip",
                       1000);
    });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc, http.request(get(server)));
    if (layered) { // never the page still compressed
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error() ==
              "unsupported Content-Encoding \"gzip, gzip\" (lol decodes gzip and deflate)");
    } else {
        REQUIRE(res.has_value());
        CHECK(res->body == html);
    }
}

TEST_CASE("web http: a gzip body cut short is an error, not half a page", "[app][web]") {
    const auto gz = lol::test::gzip(page(20'000));
    const FakeServer server(
        [&gz](const Received&) { return encoded(gz.substr(0, gz.size() / 2), "gzip", 512); });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc, http.request(get(server)));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == "gzip body cut short");
}

TEST_CASE("web http: fetch keeps a cookie set on a 302 and lands on the final URL", "[app][web]") {
    std::string origin;
    const FakeServer server([&origin](const Received& r) {
        if (r.target == "/start") {
            return Script{Send{http_response(
                302,
                "",
                std::format("Location: {}/landed\r\nSet-Cookie: s=k1; Path=/\r\n", origin))}};
        }
        if (r.header("Cookie").value_or("") != "s=k1") {
            return Script{Send{http_response(403, "no cookie")}};
        }
        return Script{
            Send{http_response(200, "<html><p>in</p></html>", "Content-Type: text/html\r\n")}};
    });
    origin = server.url("");
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    lol::tools::web::FetchState state;
    auto res = run(ioc, state.get(http, origin + "/start"));
    REQUIRE(res.has_value());
    CHECK(res->status == 200);
    CHECK(res->final_url == origin + "/landed");
    CHECK(res->hops == 1);
    CHECK(res->body == "<html><p>in</p></html>");
}

TEST_CASE("web http: a page request arrives as desktop Chrome sends it, nothing of lol in it",
          "[app][web]") {
    const FakeServer server([](const Received&) { return Script{Send{http_response(200, "ok")}}; });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    REQUIRE(run(ioc, http.request(get(server))).has_value());
    const auto got = server.requests();
    REQUIRE(got.size() == 1);
    std::vector<std::string> names;
    for (const auto& [name, value] : got.front().headers) {
        names.push_back(name);
        CHECK(value.find("lol") == std::string::npos);
    }
    // Chrome's HTTP/1.1 navigation: Host, Connection, then its own order.
    CHECK(names == std::vector<std::string>{"Host",
                                            "Connection",
                                            "sec-ch-ua",
                                            "sec-ch-ua-mobile",
                                            "sec-ch-ua-platform",
                                            "Upgrade-Insecure-Requests",
                                            "User-Agent",
                                            "Accept",
                                            "Sec-Fetch-Site",
                                            "Sec-Fetch-Mode",
                                            "Sec-Fetch-User",
                                            "Sec-Fetch-Dest",
                                            "Accept-Encoding",
                                            "Accept-Language"});
    CHECK(got.front().header("Connection") == "keep-alive");
}

TEST_CASE("web http: bytes on the wire past max_body are refused, decoded or not", "[app][web]") {
    // A small page, then bytes after its gzip trailer that decode to nothing: only a count of the
    // encoded bytes stops them.
    const auto gz = lol::test::gzip("<html><p>hi</p></html>") + std::string(256UZ * 1024, '\0');
    const FakeServer server([&gz](const Received&) { return encoded(gz, "gzip", 4096); });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto res = run(ioc, http.request(get(server, 64UZ * 1024)));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == "response body over 65536 bytes");
}

TEST_CASE("web http: a redirect not followed comes back without reading its body", "[app][web]") {
    const FakeServer server([](const Received&) {
        return Script{Send{http_response(302, std::string(4096, 'x'), "Location: /next\r\n")}};
    });
    boost::asio::io_context ioc;
    HttpsClient client;
    NetWebHttp http(client);
    auto req = get(server, 1024);
    req.follow_redirects = false;
    auto res = run(ioc, http.request(std::move(req)));
    REQUIRE(res.has_value());
    CHECK(res->status == 302);
    CHECK(res->header("location") == "/next");
    CHECK(res->body.empty());
}

TEST_CASE("web http: an MCP answer is taken from a stream the server holds open",
          "[app][web][mcp]") {
    // The answer comes in pieces, then nothing: the call waited out its whole time for the end.
    const auto call = [](const FakeServer& server, int times) {
        boost::asio::io_context ioc;
        HttpsClient client;
        NetWebHttp http(client);
        lol::tools::mcp::ServerConfig config;
        config.name = "remote";
        config.url = server.url();
        const auto transport = lol::tools::mcp::start_http(http, config);
        std::string said;
        for (int i = 0; i < times; ++i) {
            const auto r = run(
                ioc,
                transport->request("tools/call", nullptr, std::chrono::steady_clock::now() + 5s));
            said += r ? boost::json::serialize(*r) : lol::tools::mcp::describe(r.error());
        }
        return said;
    };
    const auto answer = [](const Received& r) {
        const auto id = boost::json::parse(r.body).at("id").as_int64();
        return std::format("event: message\r\ndata: {{\"jsonrpc\":\"2.0\",\"id\":{},"
                           "\"result\":{{\"n\":1}}}}\r\n\r\n",
                           id);
    };
    const FakeServer held([&answer](const Received& r) {
        const auto body = answer(r);
        return Script{Send{chunked_head(200, "text/event-stream")},
                      Send{chunk(": ping\n\n")},
                      Send{chunk(body.substr(0, 40))},
                      Send{chunk(body.substr(40))},
                      AwaitClose{}};
    });
    const FakeServer batched([&answer](const Received& r) {
        const auto one = answer(r);
        const auto at = one.find('{');
        const auto end = one.rfind('}') + 1;
        return Script{Send{chunked_head(200, "text/event-stream")},
                      Send{chunk(std::format("data: [{}]\n\n", one.substr(at, end - at)))},
                      AwaitClose{}};
    });
    const auto start = std::chrono::steady_clock::now();
    CHECK(call(held, 1) == R"({"n":1})");
    CHECK(call(batched, 1) == R"({"n":1})");
    CHECK(std::chrono::steady_clock::now() - start < 4s);

    // One that ends its stream after the answer keeps its connection.
    const FakeServer ends([&answer](const Received& r) {
        return Script{
            Send{chunked_head(200, "text/event-stream")}, Send{chunk(answer(r))}, Send{chunk({})}};
    });
    CHECK(call(ends, 3) == R"({"n":1}{"n":1}{"n":1})");
    CHECK(ends.connections() == 1);
}
