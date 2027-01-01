#include "lol/config/scrub.hpp"
#include "lol/os/places.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/web/chrome.hpp"
#include "lol/tools/web/fetch.hpp"
#include "lol/tools/web/limiter.hpp"

#include "support/cdp_fakes.hpp"
#include "support/fake_key.hpp"
#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include "support/tools_web_fakes.hpp"
#include <unistd.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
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

// No browser unless a test gives one: the machine's Chrome must never load a test's URL.
std::shared_ptr<FetchState> no_browser() {
    return std::make_shared<FetchState>(tools::web::FetchLimits{.browser = {}});
}

// A `sudo` that asks for a password, first on PATH: the machine's own is never run.
struct NoSudo {
    test::TempDir dir;
    std::string path =
        dir.path().string() + ":" + std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe)
    test::ScopedEnv env{{"PATH", path.c_str()}};

    NoSudo() {
        std::filesystem::permissions(test::put(dir, "sudo", "#!/bin/sh\nexit 1\n"),
                                     std::filesystem::perms::owner_all);
    }

    // What the run says when it has no browser.
    static std::string said() {
        return tools::web::no_browser("no Chrome or Chromium",
                                      "install --with-deps chromium",
                                      ::geteuid() == 0 || !os::kBrowserNeedsRoot);
    }
};

struct Fixture {
    NoSudo no_sudo;
    test::ToolHarness h;
    test::ScriptedHttp http;
    tools::Tool tool = tools::web::web_tool_on(no_browser());

    Fixture() { h.services.http = &http; }

    tools::ToolResult fetch(boost::json::object args) { return h.call(tool, std::move(args)); }
};

} // namespace

TEST_CASE("fetch without an HTTP client is an error", "[tools][web][fetch]") {
    test::ToolHarness h;
    const auto r = h.call(tools::web_tool(), urls({"https://a.example/"}));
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

TEST_CASE("a configured key on a page is found before its lines are one", "[tools][web][fetch]") {
    // Failure first: the page came with the key's letters and a space where its line break was,
    // which neither lol.db nor the screen takes for a key.
    Fixture f;
    const std::string key(test::kWideKey);
    const config::Scrubber known{std::vector<std::string>{key, "in-one-piece"}};
    f.h.services.scrubber = [&known] { return &known; };
    f.http.on("https://a.example/",
              test::response(200,
                             std::format("<html><title>of {0}</title><body><p>the key {0} of "
                                         "in-one-piece {1}</p></body></html>",
                                         key,
                                         test::kPemBegin)));
    const auto r = f.fetch(urls({"https://a.example/"})).content;
    INFO(r);
    CHECK_FALSE(test::holds_part_of_wide(r));
    CHECK(r.contains("title: of «redacted»"));
    CHECK(r.contains("the key «redacted» of in-one-piece")); // as it is: whoever keeps it knows it
    CHECK(r.contains(test::kPemBegin));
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
    CHECK(headers.front().first == "Connection"); // then sec-ch-ua: net puts Host first
}

TEST_CASE(
    "a page's own Markdown is asked for first, and raw asks for the page as a browser gets it",
    "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://docs.example/x",
              test::response(200, "# X\n\nSee [y](/y).\n", {{"Content-Type", "text/markdown"}}));
    f.http.on("https://docs.example/x", test::response(200, "<h1>X</h1>"));
    const auto accept = [&f] {
        for (const auto& [name, value] : f.http.requests.back().headers) {
            if (name == "Accept") {
                return value;
            }
        }
        return std::string();
    };
    const auto r = f.fetch(urls({"docs.example/x"})); // typed without a scheme, as in a browser
    CHECK(accept().starts_with("text/markdown,text/html,"));
    CHECK(r.content.starts_with("## https://docs.example/x\nstatus: 200\nsaved: "));
    CHECK(r.content.find(".md\n\n# X\n\nSee [y](/y).\n") != std::string::npos);
    auto raw = urls({"https://docs.example/x"});
    raw["raw"] = true;
    const auto html = f.fetch(raw); // its own request: the cached Markdown is no HTML
    CHECK(accept().starts_with("text/html,"));
    CHECK(html.content.ends_with("<h1>X</h1>"));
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
    CHECK(r.content.find("1.1E0") == std::string::npos);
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
    CHECK(r.content.contains("blocked (" + NoSudo::said() + ")"));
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

TEST_CASE("a long page shows its beginning, then names the sections left out by line",
          "[tools][web][fetch]") {
    Fixture f;
    std::string html = "<html><body><main>";
    for (int i = 1; i <= 12; ++i) {
        html += std::format("<h2>Part {}</h2>", i);
        for (int k = 0; k < 80; ++k) {
            html += std::format("<p>Paragraph {} of part {} says something of its own.</p>", k, i);
        }
        html += "<pre># no heading</pre>";
    }
    f.http.on("https://a.example/long", test::response(200, html + "</main></body></html>"));
    const auto r = f.fetch(urls({"https://a.example/long"}));
    CHECK(r.content.size() < 36UZ * 1024);
    CHECK(r.content.find("\n## Part 1\n") != std::string::npos);
    const auto left = r.content.find("\n\n[left out: ");
    REQUIRE(left != std::string::npos);
    INFO(r.content.substr(left));
    const auto note = r.content.substr(left);
    CHECK(note.find("read {\"path\": \"") != std::string::npos);
    CHECK(note.find("no heading") == std::string::npos);
    // The line it names is the line of the saved text.
    const auto at = note.find("line ");
    REQUIRE(at != std::string::npos);
    std::size_t line = 0;
    std::istringstream(note.substr(at + 5)) >> line;
    const auto name = note.substr(note.find("## ", at), std::string_view("## Part 12").size());
    const auto saved = r.content.find("saved: ") + 7;
    std::ifstream file(r.content.substr(saved, r.content.find('\n', saved) - saved));
    std::string text;
    for (std::size_t i = 0; i < line; ++i) {
        std::getline(file, text);
    }
    CHECK(name.starts_with(text));
    CHECK(text.starts_with("## Part "));
}

TEST_CASE("several long pages share what one result may show, so none is lost to the cap",
          "[tools][web][fetch]") {
    Fixture f;
    boost::json::array list;
    for (int i = 0; i < 20; ++i) {
        const auto url = std::format("https://h{}.example/", i);
        // 19 long ones and a short one; two-byte characters, so a cut can fall inside one.
        std::string text = std::format("page {} ", i);
        for (int k = 0; i > 0 && k < 30'000; ++k) {
            text += "é";
        }
        f.http.on(url, test::response(200, text, {{"Content-Type", "text/plain"}}));
        list.emplace_back(url);
    }
    const auto r = f.fetch(boost::json::object{{"urls", list}});
    CHECK(r.content.size() <= tools::result_cap_bytes(0));
    CHECK(r.content.find("\n\npage 0 \n") != std::string::npos);
    for (int i = 1; i < 20; ++i) {
        CHECK(r.content.find(std::format("\n\npage {} éééé", i)) != std::string::npos);
    }
    CHECK(simd::valid_utf8(r.content) == r.content);
}

TEST_CASE("a file's page on GitHub or GitLab gives the file", "[tools][web][fetch]") {
    Fixture f;
    const tools::web::Headers text{{"Content-Type", "text/plain; charset=utf-8"}};
    f.http.on("https://github.com/o/r/raw/main/src/blob/a.py",
              test::response(200, "a = 1\n", text));
    f.http.on("https://gitlab.com/g/p/-/raw/main/c.rb", test::response(200, "c = 3\n", text));
    // Another host is one when its page says so.
    f.http.on(
        "https://lab.example/g/p/-/blob/main/b.rb?ref_type=heads",
        test::response(200, R"(<meta content="GitLab" property="og:site_name"><p>an app</p>)"));
    f.http.on("https://lab.example/g/p/-/raw/main/b.rb", test::response(200, "b = 2\n", text));
    f.http.on("https://github.com/o/r/raw/main/x/-/blob/y", test::response(200, "a dir called -"));
    f.http.on("https://site.example/docs/-/blob/a/start", test::response(200, "<p>no GitLab</p>"));
    f.http.on("https://github.com/o/blob/issues/3", test::response(200, "<p>an issue</p>"));
    f.http.on("https://github.com/o/r/blob/main/gone.py",
              test::response(404, "<p>no such file</p>"));
    const auto r = f.fetch(urls({"https://github.com/o/r/blob/main/src/blob/a.py#L1-L2",
                                 "https://lab.example/g/p/-/blob/main/b.rb?ref_type=heads",
                                 "https://github.com/o/blob/issues/3",
                                 "https://github.com/o/r/blob/main/gone.py",
                                 "https://github.com/o/r/blob/main/x/-/blob/y",
                                 "https://site.example/docs/-/blob/a/start",
                                 "https://gitlab.com/g/p/-/blob/main/c.rb"}));
    CHECK(r.content.contains("a dir called -"));
    CHECK(r.content.contains("no GitLab"));
    CHECK(f.http.count("https://site.example/docs/-/raw/a/start") == 0);
    CHECK(r.content.contains("\n\nc = 3\n"));
    CHECK(f.http.count("https://gitlab.com/g/p/-/blob/main/c.rb") == 0); // known: not asked for
    INFO(r.content);
    CHECK(r.content.find("\n\na = 1\n") != std::string::npos);
    CHECK(r.content.find("\n\nb = 2\n") != std::string::npos);
    CHECK(r.content.find("\n\nan issue") != std::string::npos);
    CHECK(r.content.find("\n\nno such file") != std::string::npos);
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

TEST_CASE("requests ask only for encodings lol decodes", "[tools][web][fetch]") {
    for (const auto& headers : {tools::web::chrome_headers(), tools::web::api_headers()}) {
        const auto it = std::ranges::find_if(
            headers, [](const auto& h) { return h.first == "Accept-Encoding"; });
        REQUIRE(it != headers.end());
        CHECK(it->second == "gzip, deflate");
    }
}

TEST_CASE("fetch follows redirects itself: the transport is told not to", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(200, "<p>x</p>"));
    (void)f.fetch(urls({"https://a.example/"}));
    REQUIRE(f.http.requests.size() == 1);
    CHECK_FALSE(f.http.requests[0].follow_redirects);
}

TEST_CASE("loopback and private hosts are never cached: a fix shows on the next fetch",
          "[tools][web][fetch]") {
    for (const auto* url : {"http://127.0.0.1:8080/",
                            "http://localhost:3000/app",
                            "http://[::1]:8080/",
                            "http://192.168.1.20/",
                            "http://10.0.0.7/",
                            "http://devbox:8000/",
                            "http://app.localhost/"}) {
        Fixture f;
        f.http.on(url, test::response(200, "<p>build one</p>"));
        (void)f.fetch(urls({url}));
        f.http.on(url, test::response(200, "<p>build two</p>"));
        const auto r = f.fetch(urls({url}));
        INFO(url);
        CHECK(f.http.count(url) == 2);
        CHECK(r.content.ends_with("build two"));
        CHECK(r.content.find("cached") == std::string::npos);
    }
}

TEST_CASE("a page served from the cache says how old it is", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(200, "<p>first</p>"));
    const auto first = f.fetch(urls({"https://a.example/"}));
    CHECK(first.content.find("cached") == std::string::npos);
    const auto again = f.fetch(urls({"https://a.example/"}));
    CHECK(f.http.count("https://a.example/") == 1);
    CHECK(again.content.starts_with("## https://a.example/\nstatus: 200\ncached: 0 min ago\n"));
}

TEST_CASE("a page that builds itself with JavaScript says so, and the way out without a browser",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/",
              test::response(200,
                             "<html><head><title>App</title><script src=\"/app.js\"></script>"
                             "</head><body><div id=\"root\"></div></body></html>"));
    const auto r = f.fetch(urls({"https://a.example/"}));
    CHECK(r.content.ends_with(
        "(no text: the page builds itself with JavaScript, and headless Chrome could not read "
        "it: " +
        NoSudo::said() + ")"));
}

TEST_CASE("a picture URL is shown as a picture and saved with its own extension",
          "[tools][web][fetch]") {
    Fixture f;
    const std::string png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
    f.http.on("https://a.example/logo", test::response(200, png, {{"Content-Type", "image/png"}}));
    const auto r = f.fetch(urls({"https://a.example/logo"}));
    REQUIRE_FALSE(r.is_error);
    CHECK(test::must(r.image).media_type == "image/png");
    CHECK(r.content.find("[picture, 16 bytes, image/png] saved: ") != std::string::npos);
    CHECK(r.content.ends_with(".png"));
}

TEST_CASE("a non-ASCII URL is percent-encoded, not refused", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/Z%C3%BCrich?q=s%C3%BC%C3%9F",
              test::response(200, "<p>city page</p>"));
    const auto r = f.fetch(urls({"https://a.example/Zürich?q=süß"}));
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.ends_with("city page"));
}

TEST_CASE("Latin-1 and Windows-1252 pages read as UTF-8", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/header",
              test::response(200,
                             "<p>caf\xe9 cr\xe8me</p>",
                             {{"Content-Type", "text/html; charset=ISO-8859-1"}}));
    f.http.on(
        "https://a.example/meta",
        test::response(200,
                       "<html><head><meta charset=\"windows-1252\"></head><body><p>\x93quoted\x94 "
                       "\x80 5</p></body></html>",
                       {{"Content-Type", "text/html"}}));
    CHECK(f.fetch(urls({"https://a.example/header"})).content.ends_with("café crème"));
    CHECK(f.fetch(urls({"https://a.example/meta"})).content.ends_with("“quoted” € 5"));
}

TEST_CASE("cancelling the first caller of a URL lets the next one take over",
          "[tools][web][fetch][concurrency]") {
    boost::asio::io_context io;
    test::ScriptedHttp http;
    http.on("https://a.example/", test::response(200, "<p>page</p>"), 20ms);
    FetchState state;
    boost::asio::cancellation_signal cancel;
    boost::asio::co_spawn(io,
                          state.get(http, "https://a.example/"),
                          boost::asio::bind_cancellation_slot(
                              cancel.slot(), [](const std::exception_ptr&, const auto&) {}));
    std::optional<std::expected<tools::web::Fetched, std::string>> second;
    boost::asio::co_spawn(io,
                          state.get(http, "https://a.example/"),
                          [&second](std::exception_ptr, auto r) { second.emplace(std::move(r)); });
    while (http.requests.empty()) {
        io.run_one();
    }
    cancel.emit(boost::asio::cancellation_type::terminal);
    io.run();
    const auto got = test::must(std::move(second));
    REQUIRE(got.has_value());
    CHECK(got->body == "<p>page</p>");
    CHECK(http.count("https://a.example/") == 2);
}

namespace {

// A fetch tool whose fallback browser is the fake one, and the process groups it started.
struct ChromeFixture {
    lol::test::TempDir bin;
    lol::test::FakeDevTools devtools;
    test::ToolHarness h;
    test::ScriptedHttp http;
    std::vector<pid_t> groups;
    tools::Tool tool;

    explicit ChromeFixture(lol::test::FakeDevTools::Options options = {})
        : devtools(std::move(options))
        , tool(tools::web::web_tool_on(std::make_shared<FetchState>(tools::web::FetchLimits{
              .browser = [exe = devtools.browser(bin.path())] { return exe; }}))) {
        h.services.http = &http;
        h.services.on_spawn = [this](pid_t pgid, std::string_view) {
            groups.push_back(pgid);
            return std::uint64_t{1};
        };
        h.services.on_exit = [](std::uint64_t) {};
    }

    tools::ToolResult fetch(boost::json::object args) { return h.call(tool, std::move(args)); }

    void check_nothing_left() const {
        for (const auto g : groups) {
            CHECK(tools::group_members(g).empty());
        }
        CHECK(tools::zombie_children().empty());
    }
};

std::size_t count_calls(const lol::test::FakeDevTools& d, std::string_view method) {
    const auto calls = d.calls();
    return static_cast<std::size_t>(std::ranges::count_if(
        calls, [method](const auto& c) { return c.at("method").as_string() == method; }));
}

// The most tabs that were open at once.
int most_tabs(const lol::test::FakeDevTools& d) {
    int open = 0;
    int most = 0;
    for (const auto& c : d.calls()) {
        const auto& method = c.at("method").as_string();
        open += method == "Target.createTarget" ? 1 : method == "Target.closeTarget" ? -1 : 0;
        most = std::max(most, open);
    }
    return most;
}

} // namespace

TEST_CASE("a blocked page is read through headless Chrome before it is called blocked",
          "[tools][web][fetch][chrome]") {
    ChromeFixture f;
    f.http.on("https://cf.example/", test::response(403, test::web_fixture("blocked_cf.html")));
    const auto r = f.fetch(urls({"https://cf.example/"}));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.find("\nread by: headless Chrome: the plain request was blocked\n") !=
          std::string::npos);
    CHECK(r.content.ends_with("the page as the browser rendered it"));
    CHECK(count_calls(f.devtools, "Target.closeTarget") == 1);
    REQUIRE(f.groups.size() == 1);
    f.check_nothing_left();
}

TEST_CASE("a page that builds itself with JavaScript is read through headless Chrome",
          "[tools][web][fetch][chrome]") {
    ChromeFixture f;
    f.http.on("https://app.example/",
              test::response(200,
                             "<html><head><script src=\"/app.js\"></script></head><body><div "
                             "id=\"root\"></div></body></html>"));
    const auto r = f.fetch(urls({"https://app.example/"}));
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.find("\nread by: headless Chrome: the page builds itself with JavaScript\n") !=
          std::string::npos);
    CHECK(r.content.ends_with("the page as the browser rendered it"));
    f.check_nothing_left();
}

TEST_CASE("a page read through Chrome is named and judged as Chrome found it",
          "[tools][web][fetch][chrome]") {
    ChromeFixture f({.status = 404});
    f.http.on("https://cf.example/", test::response(403, test::web_fixture("blocked_cf.html")));
    f.http.on("https://app.example/",
              test::response(200, "<html><body><script src=\"/app.js\"></script></body></html>"));
    for (const std::string url : {"https://cf.example/", "https://app.example/"}) {
        const auto r = f.fetch(urls({url}));
        INFO(r.content);
        CHECK(r.is_error); // the page behind the challenge does not exist
        CHECK(r.content.starts_with("## " + url + "cart\nstatus: 404\nread by: headless Chrome"));
    }
}

TEST_CASE("a page Chrome finds missing is no success, also when it shows nothing",
          "[tools][web][fetch][chrome]") {
    ChromeFixture f({.status = 404, .html = "<html><body></body></html>"});
    f.http.on("https://app.example/",
              test::response(200, "<html><body><script src=\"/app.js\"></script></body></html>"));
    const auto r = f.fetch(urls({"https://app.example/"}));
    INFO(r.content);
    CHECK(r.is_error);
    CHECK(r.content.starts_with("## https://app.example/\nstatus: 404\n"));
    CHECK(r.content.ends_with(
        "see it with web {urls: [\"https://app.example/\"], look: \"desktop\"})"));
}

TEST_CASE("a page and the same page raw are saved apart", "[tools][web][fetch]") {
    Fixture f;
    const tools::web::Headers text{{"Content-Type", "text/plain"}};
    f.http.on("https://a.example/x", test::response(200, "for an agent", text));
    f.http.on("https://a.example/x", test::response(200, "for a browser", text));
    const auto saved = [&f](bool raw) {
        auto args = urls({"https://a.example/x"});
        args["raw"] = raw;
        const auto r = f.fetch(args);
        const auto at = r.content.find("saved: ") + 7;
        return std::filesystem::path(r.content.substr(at, r.content.find('\n', at) - at));
    };
    const auto page = saved(false);
    CHECK(page != saved(true));
    CHECK(test::slurp(f.h.dir, page.string()) == "for an agent");
}

TEST_CASE("a section left out is named in whole characters", "[tools][web][fetch]") {
    Fixture f;
    std::string page;
    while (page.size() < 40'000) {
        page += "a line of the page\n";
    }
    page += "\n# " + std::string(97, 'a') + "é and more\n";
    f.http.on("https://a.example/", test::response(200, page, {{"Content-Type", "text/markdown"}}));
    const auto r = f.fetch(urls({"https://a.example/"}));
    CHECK(r.content.contains("; its sections:\n"));
    CHECK(simd::valid_utf8(r.content) == r.content);
}

TEST_CASE("a page that asks for its data after it loaded is read once the data is there",
          "[tools][web][fetch][chrome]") {
    // The first as an app does it, longer than the half second after the last request; the second
    // as a challenge that lets the browser through: nothing for a while, then the real page.
    for (const bool silent : {false, true}) {
        ChromeFixture f({.data_after = 900ms, .silent = silent});
        f.http.on(
            "https://app.example/",
            test::response(200, "<html><body><script src=\"/app.js\"></script></body></html>"));
        const auto r = f.fetch(urls({"https://app.example/"}));
        INFO(r.content);
        REQUIRE_FALSE(r.is_error);
        CHECK(r.content.ends_with("the page as the browser rendered it"));
        f.check_nothing_left();
    }
}

TEST_CASE("a challenge page of any size is blocked, not the page", "[tools][web][fetch][chrome]") {
    ChromeFixture f({.html = "<html><head><title>Just a moment...</title><script>" +
                             std::string(4000, 'x') +
                             "</script></head><body><h1>shop.example</h1><p>Performing security "
                             "verification</p></body></html>"});
    f.http.on("https://cf.example/", test::response(403, test::web_fixture("blocked_cf.html")));
    const auto r = f.fetch(urls({"https://cf.example/"}));
    CHECK(r.is_error);
    CHECK(r.content.contains("blocked (still a challenge page in headless Chrome)"));
    f.check_nothing_left();
}

TEST_CASE("the saved text of a PDF is cut through no key", "[tools][web][fetch]") {
    // Failure first: the 16 MiB that are kept of it ended wherever they did.
    Fixture f;
    f.h.services.scrubber = [] { return test::fake_keys(); };
    const auto tool =
        test::put(f.h.dir,
                  "bin/pdftotext",
                  std::format("#!/bin/sh\necho begins\nhead -c {} /dev/zero | tr '\\0' '\\n'\n"
                              "printf '{}\\nmore\\n'\n",
                              (16UZ * 1024 * 1024) - (test::kFakeKey.size() / 2) - 7,
                              test::kFakeKey));
    std::filesystem::permissions(tool, std::filesystem::perms::owner_all);
    const auto dirs = std::format("{}:/usr/bin:/bin", tool.parent_path().string());
    const test::ScopedEnv path({{"PATH", dirs.c_str()}});
    f.http.on("https://a.example/doc.pdf",
              test::response(200, "%PDF-1.7 body", {{"Content-Type", "application/pdf"}}));
    CHECK(f.fetch(urls({"https://a.example/doc.pdf"})).content.contains("\nbegins"));
    int texts = 0;
    for (const auto& file : std::filesystem::directory_iterator(f.h.dir.path() / "tmp/lol/web")) {
        if (file.path().extension() == ".txt") {
            ++texts;
            const auto text = tools::read_file(file.path());
            REQUIRE(text);
            CHECK(text->size() > 15UZ * 1024 * 1024);
            CHECK_FALSE(test::holds_part_of_key(*text));
        }
    }
    CHECK(texts == 1);
}

TEST_CASE("neither the browser nor pdftotext gets a provider's key",
          "[tools][web][fetch][chrome]") {
    const test::ScopedEnv key({{"TEST_PROVIDER_KEY", "k-1"}, {"TEST_PLAIN", "p-1"}});
    SECTION("the browser") {
        ChromeFixture f;
        f.h.services.secret_env = {"TEST_PROVIDER_KEY"};
        f.http.on("https://cf.example/", test::response(403, test::web_fixture("blocked_cf.html")));
        SECTION("that reads a page") {
            REQUIRE_FALSE(f.fetch(urls({"https://cf.example/"})).is_error);
        }
        SECTION("that looks at one") {
            const test::ScopedEnv path({{"PATH", f.bin.path().c_str()}});
            auto look = urls({"https://cf.example/"});
            look["look"] = true;
            REQUIRE_FALSE(f.fetch(look).is_error);
        }
        const auto env = test::slurp(f.bin, "env");
        CHECK(env.contains("TEST_PLAIN"));
        CHECK_FALSE(env.contains("TEST_PROVIDER_KEY"));
    }
    SECTION("pdftotext") {
        Fixture f;
        f.h.services.secret_env = {"TEST_PROVIDER_KEY"};
        const auto tool = test::put(
            f.h.dir, "bin/pdftotext", "#!/bin/sh\necho \"[$TEST_PLAIN$TEST_PROVIDER_KEY]\"\n");
        std::filesystem::permissions(tool, std::filesystem::perms::owner_all);
        const test::ScopedEnv path({{"PATH", tool.parent_path().c_str()}});
        f.http.on("https://a.example/doc.pdf",
                  test::response(200, "%PDF-1.7 body", {{"Content-Type", "application/pdf"}}));
        CHECK(f.fetch(urls({"https://a.example/doc.pdf"})).content.contains("\n[p-1]"));
    }
}

TEST_CASE("a page still blocked in headless Chrome names a browser MCP",
          "[tools][web][fetch][chrome]") {
    ChromeFixture f({.html = test::web_fixture("blocked_cf.html")});
    f.http.on("https://cf.example/", test::response(403, test::web_fixture("blocked_cf.html")));
    const auto r = f.fetch(urls({"https://cf.example/"}));
    CHECK(r.is_error);
    CHECK(r.content.find("blocked (still a challenge page in headless Chrome)") !=
          std::string::npos);
    CHECK(r.content.find("browser MCP") != std::string::npos);
    f.check_nothing_left();
}

TEST_CASE("eight pages, some through Chrome, are read side by side in one browser",
          "[tools][web][fetch][chrome][concurrency]") {
    // Each plain request takes 100 ms, each Chrome page 300 ms to load and 500 ms to settle. Told
    // by the tabs that are open at once, not by the clock: a busy machine takes seconds for this.
    ChromeFixture f({.load_delay = 300ms});
    boost::json::array list;
    for (int i = 0; i < 8; ++i) {
        const auto url = std::format("https://h{}.example/", i);
        f.http.on(url,
                  i % 2 == 0 ? test::response(403, test::web_fixture("blocked_cf.html"))
                             : test::response(200, std::format("<p>plain page {}</p>", i)),
                  100ms);
        list.emplace_back(url);
    }
    const auto r = f.fetch(boost::json::object{{"urls", list}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK(count_calls(f.devtools, "Target.createTarget") == 4);
    CHECK(f.groups.size() == 1); // one browser for the call
    CHECK(most_tabs(f.devtools) > 1);
    f.check_nothing_left();
}

TEST_CASE("a public URL that redirects to a loopback server is never cached",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/dev",
              test::response(302, "", {{"Location", "http://127.0.0.1:8080/"}}));
    f.http.on("http://127.0.0.1:8080/", test::response(200, "<p>build one</p>"));
    (void)f.fetch(urls({"https://a.example/dev"}));
    f.http.on("http://127.0.0.1:8080/", test::response(200, "<p>build two</p>"));
    const auto r = f.fetch(urls({"https://a.example/dev"}));
    CHECK(f.http.count("http://127.0.0.1:8080/") == 2);
    CHECK(r.content.ends_with("build two"));
}

TEST_CASE("a script page whose browser fallback fails keeps the little text it has",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/",
              test::response(200,
                             "<html><body><p>All systems up.</p>"
                             "<script src=\"/analytics.js\"></script></body></html>"));
    const auto r = f.fetch(urls({"https://a.example/"}));
    CHECK_FALSE(r.is_error);
    CHECK(r.content.ends_with("All systems up."));
    CHECK(r.content.find("\nnote: the page may build itself with JavaScript, and headless Chrome "
                         "could not read it: no Chrome or Chromium") != std::string::npos);
    const auto saved = r.content.substr(r.content.find("\nsaved: ") + 8);
    const auto file = tools::read_file(saved.substr(0, saved.find('\n')));
    REQUIRE(file.has_value());
    CHECK(file->find("All systems up.") != std::string::npos);
}

TEST_CASE("of many pictures the first URL's is attached, whichever lands first",
          "[tools][web][fetch]") {
    Fixture f;
    const std::string png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
    f.http.on("https://a.example/1.gif",
              test::response(200, "GIF89a", {{"Content-Type", "image/gif"}}),
              30ms);
    f.http.on("https://a.example/2.png", test::response(200, png, {{"Content-Type", "image/png"}}));
    const auto r = f.fetch(urls({"https://a.example/1.gif", "https://a.example/2.png"}));
    REQUIRE_FALSE(r.is_error);
    CHECK(test::must(r.image).media_type == "image/gif");
    CHECK(r.content.find("[picture, 16 bytes, image/png] saved: ") != std::string::npos);
}

TEST_CASE("a URL as typed in a browser is fetched, whatever its query holds",
          "[tools][web][fetch]") {
    using tools::web::full_url;
    CHECK(full_url("docs.example/x?next=https://b.example/") ==
          "https://docs.example/x?next=https://b.example/");
    CHECK(full_url(" localhost:3000/a b\n") == "http://localhost:3000/a%20b");
    CHECK(full_url("[::1]:3000/x") == "http://[::1]:3000/x");
    CHECK(full_url("http://[::1]:3000/x[1]") == "http://[::1]:3000/x%5B1%5D");
    CHECK(full_url("file:///etc/hosts") == "file:///etc/hosts"); // refused by name, not changed
    CHECK(full_url("bücher.example/straße") == "https://xn--bcher-kva.example/stra%C3%9Fe");
    CHECK(full_url("me:pw@docs.example/x@y") == "https://me:pw@docs.example/x@y");
    CHECK(full_url("me:pw@localhost:3000/") == "http://me:pw@localhost:3000/");
    Fixture f;
    f.http.on("https://a.example/issues?f%5Bstate%5D=open&done=100%25",
              test::response(200, "<p>the issues</p>"));
    const auto r = f.fetch(urls({"https://a.example/issues?f[state]=open&done=100%"}));
    INFO(r.content);
    CHECK(r.content.ends_with("the issues"));
}

TEST_CASE("a redirect to a URL no RFC allows is followed as a browser does",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/1",
              test::response(302, "", {{"Location", "/my files?f[a]=1&b=50%"}}));
    f.http.on("https://a.example/my%20files?f%5Ba%5D=1&b=50%25",
              test::response(302, "", {{"Location", "?page=2"}}));
    f.http.on("https://a.example/my%20files?page=2", test::response(200, "<p>landed</p>"));
    const auto r = f.fetch(urls({"https://a.example/1"}));
    INFO(r.content);
    CHECK(r.content.ends_with("landed"));
}

TEST_CASE("a login in a URL is told to its server in a header, and to no other",
          "[tools][web][fetch]") {
    // It was dropped without a word, and the answer was a 401.
    Fixture f;
    const auto auth = [&f](std::size_t n) {
        const auto& headers = f.http.requests.at(n).headers;
        const auto it =
            std::ranges::find(headers, "Authorization", &tools::web::Headers::value_type::first);
        return it == headers.end() ? std::string("none") : it->second;
    };
    f.http.on("https://a.example/in", test::response(302, "", {{"Location", "/page"}}));
    f.http.on("https://a.example/page",
              test::response(302, "", {{"Location", "https://b.example/"}}));
    f.http.on("https://b.example/", test::response(200, "<p>landed</p>"));
    const auto r = f.fetch(urls({"https://u:p%40w@a.example/in"}));
    INFO(r.content);
    CHECK(r.content.ends_with("landed"));
    REQUIRE(f.http.requests.size() == 3);
    CHECK(auth(0) == "Basic dTpwQHc="); // u:p@w
    CHECK(auth(1) == "Basic dTpwQHc=");
    CHECK(auth(2) == "none");
    f.http.on("https://c.example/", test::response(200, "<p>private</p>"));
    const auto token = f.fetch(urls({"https://tok@c.example/"}));
    CHECK(auth(3) == "Basic dG9rOg==");                          // tok:
    CHECK(token.content.starts_with("## https://c.example/\n")); // where it was read, no secret
}

namespace {

// A server that never ends its answer: what it says at first, then nothing that ends it.
class Endless final : public tools::web::Http {
public:
    explicit Endless(std::string says) : says_(std::move(says)) {}

    int asked = 0;

    boost::asio::awaitable<std::expected<tools::web::HttpResponse, std::string>>
    request(tools::web::HttpRequest req) override {
        ++asked;
        CHECK_FALSE(req.enough(says_));
        boost::asio::steady_timer t(co_await boost::asio::this_coro::executor, 30s);
        (void)co_await t.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
        co_return std::unexpected("request cancelled"); // as net's client: no throw
    }

private:
    std::string says_;
};

} // namespace

TEST_CASE("a login in a URL is in nothing that is said of it", "[tools][web][fetch]") {
    // An answer goes to lol.db, the screen and the judge, and a page to a file.
    const auto clean = [](const tools::ToolResult& r) {
        INFO(r.content);
        CHECK_FALSE(r.content.contains("letmein"));
        CHECK_FALSE(r.content.contains("ci:"));
    };
    SECTION("no answer") {
        Fixture f;
        f.http.routes["https://a.example/x?to=me@b.example"].error = "connection refused";
        const auto r = f.fetch(urls({"https://ci:letmein@a.example/x?to=me@b.example"}));
        clean(r);
        CHECK(r.content == "## https://a.example/x?to=me@b.example\nerror: connection refused");
    }
    SECTION("no end") {
        Endless http("data: 1\n\n");
        test::ToolHarness h;
        h.services.http = &http;
        const auto tool = tools::web::web_tool_on(std::make_shared<FetchState>(
            tools::web::FetchLimits{.page = std::chrono::milliseconds(50), .browser = {}}));
        const auto r = h.call(tool, urls({"ci:letmein@a.example/events"}));
        clean(r);
        CHECK(r.content.starts_with("## https://a.example/events\nerror: "));
        CHECK(r.content.contains("`curl -sN -m 10 https://a.example/events`"));
    }
    SECTION("a redirect that leads nowhere") {
        const std::string to = GENERATE("https://", "//");
        Fixture f;
        f.http.on("https://a.example/",
                  test::response(302, "", {{"Location", to + "ci:letmein@[b/"}}));
        const auto r = f.fetch(urls({"https://a.example/"}));
        clean(r);
        CHECK(r.content.contains("bad redirect target \"" + to + "[b/\""));
    }
}

TEST_CASE("a login in a URL is in nothing that is said of it by way of Chrome",
          "[tools][web][fetch][chrome]") {
    // The one that shows no text, and the one that renders no document at all.
    const std::string html = GENERATE("<html><body></body></html>", "");
    ChromeFixture f({.html = html});
    f.http.on("https://app.example/",
              test::response(200, "<html><body><script src=\"/app.js\"></script></body></html>"));
    const auto r = f.fetch(urls({"https://ci:letmein@app.example/"}));
    INFO(r.content);
    CHECK_FALSE(r.content.contains("letmein"));
    CHECK(r.content.contains(html.empty() ? "chrome: https://app.example/ rendered no document"
                                          : "web {urls: [\"https://app.example/\"]"));
    const auto at = r.content.find("\nsaved: ") + 8;
    const auto saved = test::slurp(f.h.dir, r.content.substr(at, r.content.find('\n', at) - at));
    CHECK(saved.contains("the page builds itself with JavaScript"));
    CHECK_FALSE(saved.contains("letmein"));
    // Chrome is told, or it would show the page of a stranger.
    const auto calls = f.devtools.calls();
    CHECK(std::ranges::any_of(calls, [](const auto& c) {
        return c.at("method") == "Page.navigate" &&
               c.at("params").at("url") == "https://ci:letmein@app.example/";
    }));
}

TEST_CASE("a download that may have been cut short is an error and no file, a page is read",
          "[tools][web][fetch]") {
    // Half a PDF was saved as if it were the whole one: its server closed TLS without a word.
    const auto pdf = "%PDF-1.7\n1 0 obj\n";
    const auto zip = std::string("PK\x03\x04\0\0\0", 7);

    struct Case {
        const char* type;
        std::string body;
        bool raw = false;
        bool read = false;
    };

    const auto c = GENERATE_REF(Case{.type = "application/pdf", .body = pdf},
                                Case{.type = "text/plain", .body = pdf},
                                Case{.type = "application/pdf", .body = pdf, .raw = true},
                                Case{.type = "image/png", .body = "\x89PNG\r\n"},
                                Case{.type = "image/svg+xml", .body = "<svg>", .raw = true},
                                Case{.type = "image/svg+xml", .body = "<svg>"},
                                Case{.type = "application/zip", .body = zip},
                                Case{.type = "application/zip", .body = "no zero in it yet"},
                                Case{.type = "text/plain", .body = zip},
                                Case{.type = "", .body = zip, .raw = true},
                                Case{.type = "text/html", .body = "<p>half", .raw = true},
                                Case{.type = "text/html", .body = "<p>all of it", .read = true},
                                Case{.type = "", .body = "all of it", .read = true},
                                Case{.type = "application/json", .body = "[1]", .read = true});
    CAPTURE(c.type, c.body, c.raw);
    Fixture f;
    auto answer = test::response(200, c.body, {{"Content-Type", c.type}});
    answer.maybe_cut = true;
    f.http.on("https://a.example/f", answer);
    auto args = urls({"https://a.example/f"});
    args["raw"] = c.raw;
    const auto r = f.fetch(args);
    INFO(r.content);
    CHECK(r.is_error == !c.read);
    CHECK(r.content.contains("\nsaved: ") == c.read);
    if (!c.read) {
        CHECK(r.content.starts_with("## https://a.example/f\nerror: "));
        CHECK(r.content.contains(std::format("{} bytes", c.body.size())));
        const auto kept = f.h.dir / "tmp/lol/web";
        CHECK((!std::filesystem::exists(kept) || std::filesystem::is_empty(kept)));
    }
    // Nor is it what the next call gets, once the server has all of it again.
    f.http.on("https://a.example/f",
              test::response(200, "whole", {{"Content-Type", "text/plain"}}));
    CHECK(f.fetch(urls({"https://a.example/f"})).content.contains("whole"));
}

TEST_CASE("half a page does not take the place of the whole one on disk", "[tools][web][fetch]") {
    Fixture f;
    const auto saved = [](const std::string& said) {
        const auto at = said.find("\nsaved: ") + 8;
        return said.substr(at, said.find_first_of(" \n", at) - at);
    };
    const auto args = urls({"https://a.example/f"});
    auto half = test::response(200, "first", {{"Content-Type", "text/plain"}});
    half.maybe_cut = true;
    f.http.on("https://a.example/f", half);
    const auto cut = f.fetch(args).content;
    INFO(cut);
    CHECK(cut.contains("the end may be missing"));
    f.http.on("https://a.example/f",
              test::response(200, "first and last", {{"Content-Type", "text/plain"}}));
    const auto whole = f.fetch(args).content;
    INFO(whole);
    CHECK_FALSE(whole.contains("the end may be missing"));
    CHECK(saved(whole) != saved(cut));
}

TEST_CASE("a page that never ends is given up, and said to be a stream", "[tools][web][fetch]") {
    // A keep-alive now and then kept the transport's own silence limit from ending it: for ever.
    const auto said = [](std::string body) {
        Endless http(std::move(body));
        test::ToolHarness h;
        h.services.http = &http;
        const auto state = std::make_shared<FetchState>(
            tools::web::FetchLimits{.page = std::chrono::milliseconds(50), .browser = {}});
        const auto tool = tools::web::web_tool_on(state);
        const auto began = std::chrono::steady_clock::now();
        const auto r = h.call(tool, urls({"https://a.example/events?a=1&b=2"}));
        CHECK(std::chrono::steady_clock::now() - began < 10s);
        CHECK(r.is_error);
        CHECK(http.asked == 1);
        CHECK(r.content.contains("bash: `curl -sN -m 10 'https://a.example/events?a=1&b=2'`"));
        return r.content;
    };
    CHECK(said(": keep-alive\n\n")
              .contains("14 bytes: it is an endless stream (server-sent events), not a page."));
    CHECK(said("frame").contains(
        "5 bytes: it is an endless stream (a live log, a camera), or its server is very slow."));
}

TEST_CASE("a redirect loop that a cookie ends is followed to its end", "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/", test::response(302, "", {{"Location", "/set"}}));
    f.http.on("https://a.example/", test::response(200, "<p>let in</p>"));
    f.http.on("https://a.example/set",
              test::response(302, "", {{"Location", "/"}, {"Set-Cookie", "seen=1; Path=/"}}));
    CHECK(f.fetch(urls({"https://a.example/"})).content.ends_with("let in"));
    CHECK(f.http.requests.back().headers.back() ==
          std::pair<std::string, std::string>("Cookie", "seen=1"));
}

TEST_CASE("two places of one page are one request, and a redirect keeps the place",
          "[tools][web][fetch]") {
    Fixture f;
    f.http.on("https://a.example/doc", test::response(301, "", {{"Location", "/docs/"}}));
    f.http.on("https://a.example/docs/", test::response(200, "<p>the page</p>"));
    const auto r = f.fetch(urls({"https://a.example/doc#one", "https://a.example/doc#two"}));
    INFO(r.content);
    CHECK(f.http.requests.size() == 2);
    CHECK(f.http.requests.front().url == "https://a.example/doc");
    CHECK(r.content.contains("## https://a.example/docs/#one\n"));
    CHECK(r.content.contains("## https://a.example/docs/#two\n"));
}

TEST_CASE("raw shows the page itself, not where its meta refresh leads", "[tools][web][fetch]") {
    Fixture f;
    const std::string page = "<meta http-equiv=refresh content=\"0;url=/b\"><p>moved</p>";
    f.http.on("https://a.example/", test::response(200, page));
    f.http.on("https://a.example/b", test::response(200, "<p>b</p>"));
    auto args = urls({"https://a.example/"});
    args["raw"] = true;
    CHECK(f.fetch(args).content.ends_with(page));
}

TEST_CASE("a page in any charset reads as UTF-8", "[tools][web][fetch]") {
    struct Page {
        std::string type;
        std::string body;
        std::string_view text;
    };

    const auto html = [](std::string_view charset, std::string_view text) {
        return std::format(
            "<html><head><meta charset=\"{}\"></head><body><p>{}</p></body></html>", charset, text);
    };
    const std::string wide_le("\xFF\xFE<\0p\0>\0\xE9\0t\0\xE9\0", 14);
    const std::string wide_be("\0<\0p\0>\x04\x34\x04\x30", 10);
    const std::vector<Page> pages{
        {"text/html; charset=windows-1251", "<p>\xCF\xF0\xE8\xE2\xE5\xF2</p>", "Привет"},
        {"text/html; charset=\"KOI8-R\"", "<p>\xF0\xD2\xC9\xD7\xC5\xD4</p>", "Привет"},
        {"text/html", html("iso-8859-2", "\xB3\xF3\x64\xBC"), "łódź"},
        {"text/html", html("Shift_JIS", "\x93\xFA\x96{\x8C\xEA\x87@"), "日本語①"},
        {"text/html", html("euc-jp", "\xC6\xFC\xCB\xDC\xB8\xEC"), "日本語"},
        {"text/html", html("gb2312", "\xC4\xE3\xBA\xC3\xE9\x46"), "你好镕"},
        {"text/html", html("big5", "\xA7\x41\xA6\x6E"), "你好"},
        {"text/html", html("euc-kr", "\xBE\xC8\xB3\xE7"), "안녕"},
        {"text/html", wide_le, "été"},
        {"text/html; charset=utf-16be", wide_be, "да"},
        // The header names it, the page itself is wrong about it; a byte order mark beats both.
        {"text/html; charset=windows-1251", html("utf-8", "\xE4\xE0"), "да"},
        {"text/html; charset=windows-1251", "\xEF\xBB\xBF<p>да</p>", "да"},
        // Mislabelled, UTF-8 in truth, also when it was cut inside its last character.
        {"text/html; charset=iso-8859-1", "<p>déjà vu, été", "déjà vu, été"},
        {"text/html; charset=iso-8859-1", "<p>déjà vu, été, na\xC3", "déjà vu, été, na\uFFFD"},
        {"text/html; charset=utf-8", "<p>one \xFF byte</p>", "one \uFFFD byte"},
        {"text/xml",
         "<?xml version=\"1.0\" encoding='windows-1251'?><t>\xE4\xE0</t>",
         "<?xml version=\"1.0\" encoding='windows-1251'?><t>да</t>"},
        // No charset at all, and no UTF-8.
        {"text/html", "<p>caf\xE9</p>", "café"},
        {"text/plain", "caf\xE9", "café"},
        {"text/plain; charset=utf-16le", std::string("o\0k\0\xE9\0", 6), "oké"},
    };
    for (const auto& p : pages) {
        Fixture f;
        f.http.on("https://a.example/", test::response(200, p.body, {{"Content-Type", p.type}}));
        const auto r = f.fetch(urls({"https://a.example/"}));
        INFO(p.type << "\n" << r.content);
        CHECK(r.content.ends_with(std::format("\n\n{}", p.text)));
    }
}

TEST_CASE("a page in a charset lol cannot read says so", "[tools][web][fetch]") {
    Fixture f;
    f.http.on(
        "https://a.example/",
        test::response(200, "<p>a \xE9 b</p>", {{"Content-Type", "text/html; charset=x-odd"}}));
    const auto r = f.fetch(urls({"https://a.example/"}));
    CHECK(r.content.contains("\nnote: its charset, x-odd, is unknown here"));
    CHECK(r.content.ends_with("a \uFFFD b"));
}

TEST_CASE("an API's refusal is its answer, not a challenge page", "[tools][web][fetch]") {
    Fixture f;
    const std::string why = R"({"message":"Access denied: the token lacks the scope repo"})";
    f.http.on("https://api.example/x",
              test::response(403, why, {{"Content-Type", "application/json"}}));
    const auto r = f.fetch(urls({"https://api.example/x"}));
    CHECK(r.is_error);
    CHECK(r.content.contains("the token lacks the scope repo"));
    CHECK_FALSE(r.content.contains("blocked"));
}

TEST_CASE("JSON is laid out without changing a value", "[tools][web][fetch]") {
    const auto shown = [](const std::string& body) {
        Fixture f;
        f.http.on("https://api.example/",
                  test::response(200, body, {{"Content-Type", "application/json"}}));
        const auto r = f.fetch(urls({"https://api.example/"}));
        return r.content.substr(std::min(r.content.find("\n\n") + 2, r.content.size()));
    };
    CHECK(
        shown(R"({"price":1.10,"id":18446744073709551617,"e":-0,"x":1E400})") ==
        "{\n  \"price\": 1.10,\n  \"id\": 18446744073709551617,\n  \"e\": -0,\n  \"x\": 1E400\n}");
    CHECK(shown(R"( {"k" : 1, "k":2, "s": "a,{\"\\", "u":"\u00e9", "o":{ }, "a":[ ] } )") ==
          "{\n  \"k\": 1,\n  \"k\": 2,\n  \"s\": \"a,{\\\"\\\\\",\n  \"u\": \"é\",\n  \"o\": {},\n"
          "  \"a\": []\n}");
    CHECK(shown("\xEF\xBB\xBF[1]") == "[\n  1\n]"); // with a byte order mark
    // A syntax tree nests deeper than a parser's default 32.
    const auto nested = [](std::size_t depth) {
        return std::string(depth, '[') + "7" + std::string(depth, ']');
    };
    CHECK(shown(nested(40)).contains("\n" + std::string(80, ' ') + "7\n"));
    for (const auto& as_sent :
         {nested(100'000), std::string("{\"a\":1}\n{\"a\":2}"), std::string("[1,")}) {
        CHECK(as_sent.starts_with(shown(as_sent).substr(0, 1000)));
    }
}

TEST_CASE("a page cut inside a code block closes it", "[tools][web][fetch]") {
    Fixture f;
    std::string html = "<main><h1>Top</h1><ul><li>x<pre>in a list</pre></li></ul><pre>";
    for (int i = 0; i < 4000; ++i) {
        html += std::format("line {} of ``` the code\n# a comment\n", i);
    }
    f.http.on("https://a.example/", test::response(200, html + "</pre><h2>After it</h2></main>"));
    const auto r = f.fetch(urls({"https://a.example/"}));
    const auto left = r.content.find("\n````\n\n[left out: ");
    REQUIRE(left != std::string::npos);
    const auto note = r.content.substr(left);
    CHECK(note.contains(": ## After it"));
    CHECK_FALSE(note.contains("a comment"));
}

TEST_CASE("a PDF without text says so and where it is", "[tools][web][fetch]") {
    Fixture f;
    const auto tool = test::put(f.h.dir, "bin/pdftotext", "#!/bin/sh\nprintf '\\f\\n\\f'\n");
    std::filesystem::permissions(tool, std::filesystem::perms::owner_all);
    const test::ScopedEnv path({{"PATH", tool.parent_path().c_str()}});
    f.http.on("https://a.example/scan.pdf",
              test::response(200, "%PDF-1.7 body", {{"Content-Type", "application/pdf"}}));
    const auto r = f.fetch(urls({"https://a.example/scan.pdf"}));
    CHECK(r.content.contains("PDF saved: "));
    CHECK(r.content.ends_with(".pdf (it holds no text: scanned pages)"));
}
