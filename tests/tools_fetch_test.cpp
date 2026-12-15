#include "lol/tools/builtin.hpp"
#include "lol/tools/web/chrome.hpp"
#include "lol/tools/web/fetch.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_web_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace lol;
using namespace std::chrono_literals;
using tools::web::FetchState;

namespace {

boost::json::object urls(std::initializer_list<std::string_view> list) {
    boost::json::array a;
    for (const auto u : list) {
        a.emplace_back(u);
    }
    return boost::json::object{{"urls", a}};
}

struct Fixture {
    test::ToolHarness h;
    test::ScriptedHttp http;
    tools::Tool tool = tools::fetch_tool();

    Fixture() { h.services.http = &http; }

    tools::ToolResult fetch(boost::json::object args) { return h.call(tool, std::move(args)); }
};

} // namespace

TEST_CASE("fetch without an HTTP client is an error", "[tools][web][fetch]") {
    test::ToolHarness h;
    const auto r = h.call(tools::fetch_tool(), urls({"https://a.example/"}));
    CHECK(r.is_error);
    CHECK(r.content.find("no HTTP client") != std::string::npos);
}

TEST_CASE("fetch refuses non-http URLs and reports transport errors per URL",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.routes["https://down.example/"].error = "connect: connection refused";
    const auto r = f.fetch(urls({"ftp://a.example/x", "https://down.example/"}));
    CHECK(r.is_error);
    CHECK(r.content.find("not an http(s) URL: ftp://a.example/x") != std::string::npos);
    CHECK(r.content.find("connection refused") != std::string::npos);
}

TEST_CASE("a redirect loop stops after 10 hops", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/1", test::response(302, "", {{"Location", "/2"}}));
    f.http.on("https://a.example/2", test::response(302, "", {{"Location", "/1"}}));
    const auto r = f.fetch(urls({"https://a.example/1"}));
    CHECK(r.is_error);
    CHECK(r.content.find("more than 10 redirects") != std::string::npos);
    CHECK(f.http.requests.size() == 11);
}

TEST_CASE("redirects are followed with cookies set at every hop", "[tools][web][fetch]") {
    Fixture f;
    f.http.on(
        "https://a.example/start",
        test::response(302, "", {{"Location", "/login"}, {"Set-Cookie", "session=s1; Path=/"}}));
    f.http.on("https://a.example/login",
              test::response(
                  303, "", {{"Location", "https://b.example/page"}, {"Set-Cookie", "csrf=c2"}}));
    f.http.on("https://b.example/page",
              test::response(200, "<html><title>B</title><p>landed</p></html>"));
    const auto r = f.fetch(urls({"https://a.example/start"}));
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("## https://b.example/page\nstatus: 200\ntitle: B\nsaved: "));
    CHECK(r.content.ends_with("landed"));
    REQUIRE(f.http.requests.size() == 3);
    const auto cookie = [](const tools::web::HttpRequest& req) {
        for (const auto& [k, v] : req.headers) {
            if (k == "Cookie") {
                return v;
            }
        }
        return std::string();
    };
    CHECK(cookie(f.http.requests[0]).empty());
    CHECK(cookie(f.http.requests[1]) == "session=s1");
    CHECK(cookie(f.http.requests[2]).empty()); // another host
    // A later fetch to the first host carries both cookies.
    f.http.on("https://a.example/again", test::response(200, "<p>ok</p>"));
    (void)f.fetch(urls({"https://a.example/again"}));
    CHECK(cookie(f.http.requests.back()) == "session=s1; csrf=c2");
}

TEST_CASE("requests carry a desktop Chrome's headers in Chrome's order", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(200, "<p>x</p>"));
    (void)f.fetch(urls({"https://a.example/"}));
    REQUIRE(f.http.requests.size() == 1);
    const auto& headers = f.http.requests[0].headers;
    const auto expected = tools::web::chrome_headers();
    REQUIRE(headers.size() >= expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        CHECK(headers[i].first == expected[i].first);
    }
    CHECK(headers.front().first == "sec-ch-ua");
}

TEST_CASE("a meta refresh is followed once, never twice", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/",
              test::response(200, "<meta http-equiv=refresh content=\"0;url=/b\">"));
    f.http.on("https://a.example/b",
              test::response(200, "<meta http-equiv=refresh content=\"0;url=/c\"><p>b page</p>"));
    const auto r = f.fetch(urls({"https://a.example/"}));
    CHECK(r.content.starts_with("## https://a.example/b\n"));
    CHECK(f.http.count("https://a.example/c") == 0);
}

TEST_CASE("the cache serves a repeat fetch, and one URL in flight is one request",
          "[tools][web][fetch][concurrency]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(200, "<p>cached</p>"), 30ms);
    const auto r = f.fetch(urls({"https://a.example/", "https://a.example/"}));
    CHECK_FALSE(r.is_error);
    CHECK(f.http.count("https://a.example/") == 1);
    (void)f.fetch(urls({"https://a.example/"}));
    CHECK(f.http.count("https://a.example/") == 1);
}

TEST_CASE("errors are not cached", "[tools][web][fetch]") {
    Fixture f;
    f.http.routes["https://a.example/"].error = "timeout";
    (void)f.fetch(urls({"https://a.example/"}));
    f.http.routes["https://a.example/"].error.clear();
    f.http.on("https://a.example/", test::response(200, "<p>back</p>"));
    const auto r = f.fetch(urls({"https://a.example/"}));
    CHECK_FALSE(r.is_error);
    CHECK(f.http.count("https://a.example/") == 2);
}

TEST_CASE("the cache expires after its TTL", "[tools][web][fetch]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    FetchState state(tools::web::FetchLimits{.ttl = 0ms});
    http.on("https://a.example/", test::response(200, "x"));
    CHECK(test::run(h.io, state.get(http, "https://a.example/")));
    CHECK(test::run(h.io, state.get(http, "https://a.example/")));
    CHECK(http.count("https://a.example/") == 2);
}

TEST_CASE("at most 2 requests per host and 8 overall are in flight",
          "[tools][web][fetch][concurrency]") {
    Fixture f;
    boost::json::array list;
    for (int i = 0; i < 6; ++i) {
        const auto u = std::format("https://same.example/{}", i);
        f.http.on(u, test::response(200, "<p>s</p>"), 20ms);
        list.emplace_back(u);
    }
    for (int i = 0; i < 12; ++i) {
        const auto u = std::format("https://h{}.example/", i);
        f.http.on(u, test::response(200, "<p>h</p>"), 20ms);
        list.emplace_back(u);
    }
    const auto r = f.fetch(boost::json::object{{"urls", list}});
    CHECK_FALSE(r.is_error);
    CHECK(f.http.host_max["same.example"] == 2);
    CHECK(f.http.max_in_flight == 8); // the parked same-host requests hold none of the 8
    CHECK(f.http.requests.size() == 18);
}

TEST_CASE("challenge pages are reported as blocked", "[tools][web][fetch]") {
    CHECK(tools::web::looks_blocked(403, test::web_fixture("blocked_cf.html")));
    CHECK(tools::web::looks_blocked(200, "<p>Please enable JavaScript to view this page.</p>"));
    CHECK_FALSE(tools::web::looks_blocked(403, "<p>Forbidden</p>"));
    CHECK_FALSE(tools::web::looks_blocked(200, std::string(4096, 'x') + "enable javascript"));
    Fixture f;
    f.http.on("https://cf.example/", test::response(403, test::web_fixture("blocked_cf.html")));
    const auto r = f.fetch(urls({"https://cf.example/"}));
    CHECK(r.is_error);
    CHECK(r.content.find("blocked: needs a real browser") != std::string::npos);
    CHECK(r.content.find("browser MCP") != std::string::npos);
}

TEST_CASE("JSON is pretty-printed; raw returns the body", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://api.example/x",
              test::response(
                  200, R"({"a":[1,{"b":null}],"c":"d"})", {{"Content-Type", "application/json"}}));
    f.http.on("https://a.example/raw", test::response(200, "<p>raw <b>html</b></p>"));
    const auto j = f.fetch(urls({"https://api.example/x"}));
    CHECK(j.content.ends_with(
        "{\n  \"a\": [\n    1,\n    {\n      \"b\": null\n    }\n  ],\n  \"c\": \"d\"\n}"));
    auto args = urls({"https://a.example/raw"});
    args["raw"] = true;
    CHECK(f.fetch(args).content.ends_with("<p>raw <b>html</b></p>"));
}

TEST_CASE("the full text is saved and the shown part is capped at 100 KB", "[tools][web][fetch]") {
    Fixture f;
    f.http.on(
        "https://a.example/big",
        test::response(200, std::string(150UZ * 1024, 'x'), {{"Content-Type", "text/plain"}}));
    const auto r = f.fetch(urls({"https://a.example/big"}));
    CHECK(r.content.find("[cut at 100 KB; full text: ") != std::string::npos);
    const auto at = r.content.find("saved: ") + 7;
    const auto path = r.content.substr(at, r.content.find('\n', at) - at);
    CHECK(path.starts_with(f.h.dir.path().string()));
    CHECK(std::filesystem::file_size(path) == 150 * 1024);
}

TEST_CASE("binary bodies are saved, not shown", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/x.bin",
              test::response(200,
                             std::string("\x01\x00\x02", 3),
                             {{"Content-Type", "application/octet-stream"}}));
    const auto r = f.fetch(urls({"https://a.example/x.bin"}));
    CHECK(r.content.find("[binary content, 3 bytes, application/octet-stream] saved: ") !=
          std::string::npos);
}

TEST_CASE("question goes through the summarizer; without one the page is shown",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(200, "<p>long page</p>"));
    auto args = urls({"https://a.example/"});
    args["question"] = "what is it?";
    const auto plain = f.fetch(args);
    CHECK(plain.content.find("(no summarizer configured") != std::string::npos);
    test::FakeSummarizer s;
    f.h.services.summarizer = &s;
    const auto r = f.fetch(args);
    CHECK(r.content.ends_with("the answer"));
    CHECK(r.content.find("long page") == std::string::npos);
    REQUIRE(s.questions.size() == 1);
    CHECK(s.questions[0] == "what is it?");
}

TEST_CASE("the fetch schema matches the contract", "[tools][web][fetch]") {
    const auto t = tools::fetch_tool();
    CHECK(t.name == "fetch");
    const auto& props = t.schema.at("properties").as_object();
    CHECK(props.at("urls").at("maxItems").as_int64() == 20);
    CHECK(props.contains("raw"));
    CHECK(props.contains("question"));
    CHECK(t.schema.at("required").as_array().size() == 1);
}
