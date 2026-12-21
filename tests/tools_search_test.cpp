#include "lol/tools/builtin.hpp"
#include "lol/tools/web/search.hpp"

#include "support/tools_fakes.hpp"
#include "support/tools_web_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace lol;
using namespace lol::tools::web;
using namespace std::chrono_literals;

namespace {

boost::json::object queries(std::initializer_list<std::string_view> list) {
    boost::json::array a;
    for (const auto q : list) {
        a.emplace_back(q);
    }
    return boost::json::object{{"queries", a}};
}

// A backend that answers from a table (query → hits), or fails for unknown queries.
class TableBackend final : public SearchBackend {
public:
    std::map<std::string, std::vector<SearchHit>> answers;
    int calls = 0;

    [[nodiscard]] std::string_view name() const noexcept override { return "table"; }

    boost::asio::awaitable<std::expected<std::vector<SearchHit>, std::string>>
    search(std::string query, int max) override {
        ++calls;
        const auto it = answers.find(query);
        if (it == answers.end()) {
            co_return std::unexpected("table: no such query");
        }
        auto hits = it->second;
        if (static_cast<int>(hits.size()) > max) {
            hits.resize(static_cast<std::size_t>(max));
        }
        co_return hits;
    }
};

SearchHit hit(std::string title, std::string url, std::string snippet = {}) {
    return SearchHit{
        .title = std::move(title), .url = std::move(url), .snippet = std::move(snippet)};
}

std::string header(const HttpRequest& r, std::string_view name) {
    for (const auto& [k, v] : r.headers) {
        if (k == name) {
            return v;
        }
    }
    return {};
}

} // namespace

TEST_CASE("a backend that needs a key, or a URL, says so", "[tools][web][search]") {
    test::ScriptedHttp http;
    for (const auto* name : {"brave", "tavily", "exa", "jina"}) {
        const auto b = make_search_backend({.backend = name}, http);
        REQUIRE_FALSE(b);
        CHECK(b.error().find("needs a key") != std::string::npos);
    }
    CHECK_FALSE(make_search_backend({.backend = "searxng", .url = ""}, http));
    const auto unknown = make_search_backend({.backend = "altavista"}, http);
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error().find("unknown search backend") != std::string::npos);
}

TEST_CASE("non-JSON or wrongly shaped API answers are errors; a missing section is zero hits",
          "[tools][web][search]") {
    CHECK_FALSE(parse_searxng("<html>"));
    CHECK_FALSE(parse_brave(R"({"web":{"results":{}}})"));
    const auto none = parse_brave(R"({"type":"search"})");
    REQUIRE(none);
    CHECK(none->empty());
}

TEST_CASE("duckduckgo results unwrap redirect links and skip ads", "[tools][web][search]") {
    const auto hits = parse_duckduckgo(test::web_fixture("ddg.html"));
    REQUIRE(hits);
    REQUIRE(hits->size() == 2);
    CHECK((*hits)[0].title == "Circular buffer - Wikipedia");
    CHECK((*hits)[0].url == "https://en.wikipedia.org/wiki/Circular_buffer");
    CHECK((*hits)[0].snippet ==
          "A circular buffer, circular queue, cyclic buffer or ring buffer is a data structure.");
    CHECK((*hits)[1].title == "Ring buffers & you");
    CHECK((*hits)[1].url == "https://example.com/ring");
}

TEST_CASE("each API's recorded answer parses", "[tools][web][search]") {
    const auto searx = parse_searxng(test::web_fixture("searxng.json"));
    REQUIRE(searx);
    REQUIRE(searx->size() == 2);
    CHECK((*searx)[1].snippet == "Fixed memory.");
    const auto brave = parse_brave(test::web_fixture("brave.json"));
    REQUIRE(brave);
    REQUIRE(brave->size() == 2);
    CHECK((*brave)[0].snippet == "A circular buffer is a data structure.");
    CHECK((*brave)[1].snippet == "Fixed memory, last N items.");
    const auto tavily = parse_tavily(test::web_fixture("tavily.json"));
    REQUIRE(tavily);
    CHECK(tavily->at(0).url == "https://en.wikipedia.org/wiki/Circular_buffer");
    const auto exa = parse_exa(test::web_fixture("exa.json"));
    REQUIRE(exa);
    CHECK(exa->at(0).snippet == "Fixed memory, last N items.");
    const auto jina = parse_jina(test::web_fixture("jina.json"));
    REQUIRE(jina);
    CHECK(jina->at(0).title == "Circular buffer - Wikipedia");
}

TEST_CASE("duckduckgo backs off on a rate limit, then says what to configure",
          "[tools][web][search]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    http.on("https://html.duckduckgo.com/html/?q=ring+buffer",
            test::response(202, "<div class=\"anomaly-modal\"></div>"));
    auto ddg = make_search_backend({.backend = "duckduckgo", .backoff = 1ms}, http);
    REQUIRE(ddg);
    const auto r = test::run(h.io, (*ddg)->search("ring buffer", 8));
    REQUIRE_FALSE(r);
    CHECK(r.error().find("rate-limited") != std::string::npos);
    CHECK(r.error().find("[search]") != std::string::npos);
    CHECK(http.requests.size() == 3);
}

TEST_CASE("duckduckgo recovers when the rate limit lifts", "[tools][web][search]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    const auto* const url = "https://html.duckduckgo.com/html/?q=ring+buffer";
    http.on(url, test::response(202, ""));
    http.on(url, test::response(200, test::web_fixture("ddg.html")));
    auto ddg = make_search_backend({.backend = "duckduckgo", .backoff = 1ms}, http);
    REQUIRE(ddg);
    const auto r = test::run(h.io, (*ddg)->search("ring buffer", 1));
    REQUIRE(r);
    CHECK(r->size() == 1);
}

TEST_CASE("API requests carry the vendor's auth and shape", "[tools][web][search]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    http.on("https://api.search.brave.com/res/v1/web/search?q=ring&count=3",
            test::response(200, test::web_fixture("brave.json")));
    http.on("https://api.tavily.com/search", test::response(200, test::web_fixture("tavily.json")));
    http.on("https://api.exa.ai/search", test::response(200, test::web_fixture("exa.json")));
    http.on("https://s.jina.ai/?q=ring", test::response(200, test::web_fixture("jina.json")));
    http.on("https://sx.example/search?q=ring&format=json",
            test::response(200, test::web_fixture("searxng.json")));

    auto brave = make_search_backend({.backend = "brave", .key = "kb"}, http);
    REQUIRE(test::run(h.io, (*brave)->search("ring", 3)));
    CHECK(header(http.requests.back(), "X-Subscription-Token") == "kb");

    auto tavily = make_search_backend({.backend = "tavily", .key = "kt"}, http);
    REQUIRE(test::run(h.io, (*tavily)->search("ring", 3)));
    CHECK(http.requests.back().method == "POST");
    CHECK(header(http.requests.back(), "Authorization") == "Bearer kt");
    CHECK(boost::json::parse(http.requests.back().body) ==
          boost::json::parse(R"({"query":"ring","max_results":3})"));

    auto exa = make_search_backend({.backend = "exa", .key = "ke"}, http);
    REQUIRE(test::run(h.io, (*exa)->search("ring", 3)));
    CHECK(header(http.requests.back(), "x-api-key") == "ke");

    auto jina = make_search_backend({.backend = "jina", .key = "kj"}, http);
    REQUIRE(test::run(h.io, (*jina)->search("ring", 3)));
    CHECK(header(http.requests.back(), "Authorization") == "Bearer kj");

    auto searx = make_search_backend({.backend = "searxng", .url = "https://sx.example/"}, http);
    const auto hits = test::run(h.io, (*searx)->search("ring", 1));
    REQUIRE(hits);
    CHECK(hits->size() == 1);
}

TEST_CASE("search errors never carry the response body", "[tools][web][search]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    http.on("https://api.tavily.com/search", test::response(401, "echo: key=kt-secret"));
    auto tavily = make_search_backend({.backend = "tavily", .key = "kt-secret"}, http);
    const auto r = test::run(h.io, (*tavily)->search("q", 3));
    REQUIRE_FALSE(r);
    CHECK(r.error().find("kt-secret") == std::string::npos);
    const auto bad = parse_brave("not json, key=kb-secret");
    REQUIRE_FALSE(bad);
    CHECK(bad.error().find("kb-secret") == std::string::npos);
}

TEST_CASE("a results parent of the wrong type is a shape error", "[tools][web][search]") {
    const auto r = parse_brave(R"({"web":[]})");
    REQUIRE_FALSE(r);
    CHECK(r.error().find("unexpected response shape") != std::string::npos);
}

TEST_CASE("a DuckDuckGo redirect with no body is an error, not zero results",
          "[tools][web][search]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    http.on("https://html.duckduckgo.com/html/?q=x",
            test::response(302, "", {{"Location", "https://duckduckgo.com/"}}));
    auto ddg = make_search_backend({.backend = "duckduckgo"}, http);
    REQUIRE(ddg);
    const auto r = test::run(h.io, (*ddg)->search("x", 3));
    REQUIRE_FALSE(r);
    CHECK(r.error().starts_with("duckduckgo: HTTP 302"));
}

TEST_CASE("only DuckDuckGo's own redirect links are unwrapped", "[tools][web][search]") {
    const auto hits = parse_duckduckgo(
        R"(<a class="result__a" href="https://site.example/page?uddg=https%3A%2F%2Fother.example">Site</a>)");
    REQUIRE(hits);
    REQUIRE(hits->size() == 1);
    CHECK(hits->front().url == "https://site.example/page?uddg=https%3A%2F%2Fother.example");
}

TEST_CASE("a SearXNG URL with a query or fragment is refused", "[tools][web][search]") {
    test::ScriptedHttp http;
    const auto b =
        make_search_backend({.backend = "searxng", .url = "https://sx.example/base?lang=en"}, http);
    REQUIRE_FALSE(b);
    CHECK(b.error().find("must not carry a query") != std::string::npos);
}

TEST_CASE("a refused SearXNG URL is never echoed: it may hold a credential",
          "[tools][web][search]") {
    test::ScriptedHttp http;
    const auto query = make_search_backend(
        {.backend = "searxng", .url = "https://u:pw-s3cr3t@example.com/?token=tk-s3cr3t"}, http);
    REQUIRE_FALSE(query);
    CHECK(query.error().find("must not carry a query") != std::string::npos);
    CHECK(query.error().find("s3cr3t") == std::string::npos);
    const auto frag = make_search_backend(
        {.backend = "searxng", .url = "https://u:pw-s3cr3t@example.com/#tk-s3cr3t"}, http);
    REQUIRE_FALSE(frag);
    CHECK(frag.error().find("must not carry a fragment") != std::string::npos);
    CHECK(frag.error().find("s3cr3t") == std::string::npos);
    const auto bad = make_search_backend({.backend = "searxng", .url = "ht tp://s3cr3t"}, http);
    REQUIRE_FALSE(bad);
    CHECK(bad.error().find("s3cr3t") == std::string::npos);
}

TEST_CASE("HTTP errors from an API name the backend and status", "[tools][web][search]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    http.on("https://api.tavily.com/search", test::response(401, R"({"detail":"bad key"})"));
    auto tavily = make_search_backend({.backend = "tavily", .key = "k"}, http);
    const auto r = test::run(h.io, (*tavily)->search("q", 3));
    REQUIRE_FALSE(r);
    CHECK(r.error().starts_with("tavily: HTTP 401"));
}

TEST_CASE("web search with neither a backend nor HTTP is an error", "[tools][web][search]") {
    test::ToolHarness h;
    const auto r = h.call(tools::web_tool(), queries({"x"}));
    CHECK(r.is_error);
    CHECK(r.content.find("no HTTP client") != std::string::npos);
}

TEST_CASE("web search dedupes across queries and keeps per-query errors", "[tools][web][search]") {
    test::ToolHarness h;
    TableBackend backend;
    backend.answers["a"] = {hit("A1", "https://x.example/1", "s1"),
                            hit("A2", "https://x.example/2/")};
    backend.answers["b"] = {hit("B dup", "https://X.example/2#frag", "dup"),
                            hit("B1", "https://y.example/", "s")};
    backend.answers["c"] = {hit("C dup", "https://x.example/1")};
    h.services.search = &backend;
    const auto r = h.call(tools::web_tool(), queries({"a", "b", "c", "missing"}));
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "## a\n1. A1 · https://x.example/1 · s1\n2. A2 · https://x.example/2/\n\n"
                       "## b\n1. B1 · https://y.example/ · s\n\n"
                       "## c\n(no new results: all already listed above)\n\n"
                       "## missing\nerror: table: no such query");
    CHECK(backend.calls == 4);
}

TEST_CASE("web search fails only when every query failed; max caps results",
          "[tools][web][search]") {
    test::ToolHarness h;
    TableBackend backend;
    backend.answers["a"] = {
        hit("1", "https://a/1"), hit("2", "https://a/2"), hit("3", "https://a/3")};
    h.services.search = &backend;
    CHECK(h.call(tools::web_tool(), queries({"nope"})).is_error);
    auto args = queries({"a"});
    args["max"] = 2;
    const auto r = h.call(tools::web_tool(), args);
    CHECK(r.content == "## a\n1. 1 · https://a/1\n2. 2 · https://a/2");
}

TEST_CASE("dedupe keys ignore fragments, trailing slashes and case of scheme and host",
          "[tools][web][search]") {
    CHECK(dedupe_key("HTTPS://Example.COM/a/#x") == dedupe_key("https://example.com/a"));
    CHECK(dedupe_key("https://example.com/") == dedupe_key("https://example.com"));
    CHECK(dedupe_key("https://example.com/a?q=1") != dedupe_key("https://example.com/a?q=2"));
}

TEST_CASE("a DuckDuckGo page without result markup is an error, not zero results",
          "[tools][web][search]") {
    // What an undecoded gzip body, a consent page or a new layout looks like to the parser.
    const auto bytes = parse_duckduckgo(std::string("\x1f\x8b\x08\x00 binary", 11));
    REQUIRE_FALSE(bytes);
    CHECK(bytes.error().starts_with("duckduckgo: no results markup in the page (11 bytes)"));
    const auto other = parse_duckduckgo("<html><body><p>Welcome</p></body></html>");
    CHECK_FALSE(other);
}

TEST_CASE("a DuckDuckGo page that says no results is zero hits", "[tools][web][search]") {
    const auto none = parse_duckduckgo(
        R"(<div id="links" class="results"><div class="no-results">No results.</div></div>)");
    REQUIRE(none);
    CHECK(none->empty());
}

TEST_CASE("a DuckDuckGo search arrives as one typed into its own page", "[tools][web][search]") {
    test::ToolHarness h;
    test::ScriptedHttp http;
    http.on(
        "https://html.duckduckgo.com/html/?q=x",
        test::response(
            200,
            R"(<div class="results"><a class="result__a" href="https://a.example/">A</a></div>)"));
    auto ddg = make_search_backend({.backend = "duckduckgo"}, http);
    REQUIRE(ddg);
    REQUIRE(test::run(h.io, (*ddg)->search("x", 3)));
    REQUIRE(http.requests.size() == 1);
    const auto& headers = http.requests.front().headers;
    const auto value = [&headers](std::string_view name) {
        for (const auto& [k, v] : headers) {
            if (k == name) {
                return v;
            }
        }
        return std::string();
    };
    CHECK(value("Sec-Fetch-Site") == "same-origin");
    CHECK(value("Referer") == "https://html.duckduckgo.com/");
    CHECK(value("User-Agent").find("Chrome/") != std::string::npos);
}
