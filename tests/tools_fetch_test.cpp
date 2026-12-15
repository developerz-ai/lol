#include "lol/tools/builtin.hpp"
#include "lol/tools/web/chrome.hpp"
#include "lol/tools/web/fetch.hpp"
#include "lol/tools/web/limiter.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_web_fakes.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <optional>
#include <thread>
#include <vector>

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

TEST_CASE("the semaphore holds its bound on a multi-threaded executor without a strand",
          "[tools][web][fetch][concurrency]") {
    boost::asio::io_context io(4);
    tools::web::Semaphore sem(2);
    std::atomic<int> in_use{0};
    std::atomic<int> peak{0};
    std::atomic<int> done{0};
    for (int i = 0; i < 200; ++i) {
        boost::asio::co_spawn(
            io,
            [](tools::web::Semaphore& s,
               std::atomic<int>& use,
               std::atomic<int>& top,
               std::atomic<int>& finished) -> boost::asio::awaitable<void> {
                const auto permit = co_await s.take();
                const int now = ++use;
                int seen = top.load();
                while (now > seen && !top.compare_exchange_weak(seen, now)) {
                }
                co_await boost::asio::post(co_await boost::asio::this_coro::executor,
                                           boost::asio::use_awaitable);
                --use;
                ++finished;
            }(sem, in_use, peak, done),
            boost::asio::detached);
    }
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&io] { io.run(); });
    }
    for (auto& t : threads) {
        t.join();
    }
    CHECK(done == 200);
    CHECK(peak <= 2);
    CHECK(sem.available() == 2);
}

TEST_CASE("a waiter cancelled before it parks leaves the queue and leaks no slot",
          "[tools][web][fetch][concurrency]") {
    boost::asio::io_context io;
    tools::web::Semaphore sem(1);
    std::optional<tools::web::Semaphore::Permit> held;
    lol::test::run(io, [](tools::web::Semaphore& s, auto& out) -> boost::asio::awaitable<void> {
        out.emplace(co_await s.take());
    }(sem, held));
    REQUIRE(sem.available() == 0);
    boost::asio::cancellation_signal cancel;
    bool threw = false;
    boost::asio::co_spawn(
        io,
        sem.acquire(),
        boost::asio::bind_cancellation_slot(
            cancel.slot(), [&threw](const std::exception_ptr& e) { threw = e != nullptr; }));
    cancel.emit(boost::asio::cancellation_type::terminal); // before it ever runs
    io.restart();
    io.run();
    CHECK(threw);
    held.reset(); // the only holder gives its slot back: nobody is left waiting for it
    CHECK(sem.available() == 1);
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

TEST_CASE("HTTP errors and challenge pages are not cached", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(429, "slow down"));
    f.http.on("https://a.example/", test::response(200, "<p>back</p>"));
    CHECK(f.fetch(urls({"https://a.example/"})).is_error);
    const auto r = f.fetch(urls({"https://a.example/"}));
    CHECK_FALSE(r.is_error);
    CHECK(r.content.find("back") != std::string::npos);
    CHECK(f.http.count("https://a.example/") == 2);
}

TEST_CASE("the cache is bounded by the bytes it holds", "[tools][web][fetch]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    FetchState state(tools::web::FetchLimits{.max_cached_bytes = 2500});
    for (int i = 0; i < 4; ++i) {
        const auto u = std::format("https://a.example/{}", i);
        http.on(u, test::response(200, std::string(1000, 'x')));
        CHECK(test::run(h.io, state.get(http, u)));
    }
    CHECK(state.cached() == 2);
}

TEST_CASE("two URLs that land on one final URL keep separate files", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/1", test::response(302, "", {{"Location", "/final"}}));
    f.http.on("https://a.example/2", test::response(302, "", {{"Location", "/final"}}));
    f.http.on("https://a.example/final",
              test::response(200, "first body", {{"Content-Type", "text/plain"}}));
    f.http.on("https://a.example/final",
              test::response(200, "second body", {{"Content-Type", "text/plain"}}));
    const auto one = f.fetch(urls({"https://a.example/1"}));
    const auto two = f.fetch(urls({"https://a.example/2"}));
    const auto path_of = [](const std::string& text) {
        const auto at = text.find("saved: ") + 7;
        return text.substr(at, text.find('\n', at) - at);
    };
    REQUIRE(path_of(one.content) != path_of(two.content));
    CHECK(tools::read_file(path_of(one.content)).value_or("") == "first body");
    CHECK(tools::read_file(path_of(two.content)).value_or("") == "second body");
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

TEST_CASE("a JSON or text 200 that mentions a captcha is content, not a challenge",
          "[tools][web][fetch]") {
    CHECK_FALSE(tools::web::looks_blocked(200, "application/json", R"({"captcha":false})"));
    CHECK_FALSE(tools::web::looks_blocked(200, "text/plain", "captcha docs"));
    Fixture f;
    f.http.on("https://api.example/x",
              test::response(200, R"({"captcha":false})", {{"Content-Type", "application/json"}}));
    auto args = urls({"https://api.example/x"});
    args["raw"] = true;
    const auto r = f.fetch(args);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.ends_with(R"({"captcha":false})"));
}

TEST_CASE("a short HTML 200 that mentions a captcha is content, not a challenge",
          "[tools][web][fetch]") {
    CHECK_FALSE(tools::web::looks_blocked(
        200, "text/html", "<html><body><h1>v2.3</h1><p>Added CAPTCHA support.</p></body></html>"));
    CHECK_FALSE(tools::web::looks_blocked(200, "text/html", "<p>Access denied errors fixed.</p>"));
}

TEST_CASE("JSON with a non-integer number is shown as sent, never re-serialized",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://api.example/n",
              test::response(200,
                             R"({"price":1.10,"id":18446744073709551617})",
                             {{"Content-Type", "application/json"}}));
    const auto r = f.fetch(urls({"https://api.example/n"}));
    CHECK(r.content.find("1.10") != std::string::npos);
    CHECK(r.content.find("18446744073709551617") != std::string::npos);
    CHECK(r.content.find("E0") == std::string::npos);
}

TEST_CASE("challenge pages are reported as blocked", "[tools][web][fetch]") {
    CHECK(tools::web::looks_blocked(403, "text/html", test::web_fixture("blocked_cf.html")));
    CHECK(tools::web::looks_blocked(
        200, "text/html", "<p>Please enable JavaScript to view this page.</p>"));
    CHECK_FALSE(tools::web::looks_blocked(403, "text/html", "<p>Forbidden</p>"));
    CHECK_FALSE(
        tools::web::looks_blocked(200, "text/html", std::string(4096, 'x') + "enable javascript"));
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

TEST_CASE("raw keeps JSON byte for byte and never extracts a PDF", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://api.example/x",
              test::response(200, R"({"a":1})", {{"Content-Type", "application/json"}}));
    f.http.on("https://a.example/doc.pdf",
              test::response(200, "%PDF-1.7 body", {{"Content-Type", "application/pdf"}}));
    auto json_args = urls({"https://api.example/x"});
    json_args["raw"] = true;
    CHECK(f.fetch(json_args).content.ends_with(R"({"a":1})"));
    auto pdf_args = urls({"https://a.example/doc.pdf"});
    pdf_args["raw"] = true;
    const auto pdf = f.fetch(pdf_args);
    CHECK(pdf.content.find("[13 bytes, application/pdf] saved: ") != std::string::npos);
    CHECK(pdf.content.ends_with(".pdf")); // saved as it came, not run through pdftotext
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

TEST_CASE("a binary body that cannot be saved is a failed item, raw or not",
          "[tools][web][fetch]") {
    Fixture f;
    test::put(f.h.dir, "tmp/lol/web", "a file where the scratch dir should be");
    f.http.on("https://a.example/doc.pdf",
              test::response(200, "%PDF-1.7 body", {{"Content-Type", "application/pdf"}}));
    f.http.on("https://a.example/x.bin",
              test::response(200,
                             std::string("\x01\x00\x02", 3),
                             {{"Content-Type", "application/octet-stream"}}));
    auto raw_pdf = urls({"https://a.example/doc.pdf"});
    raw_pdf["raw"] = true;
    const auto pdf = f.fetch(raw_pdf);
    CHECK(pdf.is_error);
    CHECK(pdf.content.find("saving failed") != std::string::npos);
    const auto bin = f.fetch(urls({"https://a.example/x.bin"}));
    CHECK(bin.is_error);
    CHECK(bin.content.find("saving failed") != std::string::npos);
}

TEST_CASE("question goes through the summarizer; without an answer the page stays out",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(200, "<p>long page</p>"));
    auto args = urls({"https://a.example/"});
    args["question"] = "what is it?";
    const auto plain = f.fetch(args);
    CHECK(plain.content.find("question not answered: no summarizer configured; the page is at ") !=
          std::string::npos);
    CHECK(plain.content.find("long page") == std::string::npos);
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

TEST_CASE("a question with neither an answer nor a saved page is a failure",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(200, "<p>the page</p>"));
    (void)test::put(f.h.dir, "tmp/lol/web", "a file where the directory belongs");
    auto args = urls({"https://a.example/"});
    args["question"] = "what is it?";
    const auto r = f.fetch(args);
    CHECK(r.is_error); // the page reached no one
    CHECK(r.content.find("not saved") != std::string::npos);
}
