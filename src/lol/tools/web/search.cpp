// web search (contracts § 3 + § 3a): queries in parallel (max 4 in flight), results deduped by URL
// across queries, ranked `title · url · snippet` per query.

#include "lol/tools/web/search.hpp"

#include "lol/tools/services.hpp"
#include "lol/tools/web/chrome.hpp"
#include "lol/tools/web/html.hpp"
#include "lol/tools/web/limiter.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/url/parse.hpp>
#include <boost/url/url.hpp>

#include <algorithm>
#include <cctype>
#include <exception>
#include <format>
#include <functional>
#include <set>
#include <utility>

namespace lol::tools::web {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kSnippetMax = 300;

std::string clean(std::string_view text) {
    // Some APIs put <strong>/<b> highlights and entities in snippets.
    auto doc = parse_html(text);
    auto out = text_of(*doc);
    if (out.size() > kSnippetMax) {
        out.resize(kSnippetMax);
        out += "…";
    }
    return out;
}

std::string str(const json::object& o, std::string_view key) {
    if (const auto* v = o.if_contains(key); v != nullptr && v->is_string()) {
        return std::string(v->get_string());
    }
    return {};
}

std::expected<json::value, std::string> parse_json(std::string_view body, std::string_view who) {
    boost::system::error_code ec;
    auto v = json::parse(body, ec);
    if (ec) {
        // Never the body: a provider may echo the request's key in it.
        return std::unexpected(
            std::format("{}: response is not JSON ({} bytes, {})", who, body.size(), ec.message()));
    }
    return v;
}

// [ {title_key, url_key, snippet_key…} ] under a path of object keys.
std::expected<std::vector<SearchHit>, std::string>
hits_at(std::string_view body,
        std::string_view who,
        std::initializer_list<std::string_view> path,
        std::string_view title_key,
        std::string_view url_key,
        std::initializer_list<std::string_view> snippet_keys) {
    auto v = parse_json(body, who);
    if (!v) {
        return std::unexpected(v.error());
    }
    const json::value* cur = &*v;
    for (const auto key : path) {
        if (!cur->is_object()) {
            return std::unexpected(std::format("{}: unexpected response shape", who));
        }
        if (!cur->get_object().contains(key)) {
            return std::vector<SearchHit>{}; // no results section: zero hits, not an error
        }
        cur = &cur->get_object().at(key);
    }
    if (!cur->is_array()) {
        return std::unexpected(std::format("{}: unexpected response shape", who));
    }
    std::vector<SearchHit> out;
    for (const auto& r : cur->get_array()) {
        if (!r.is_object()) {
            continue;
        }
        const auto& o = r.get_object();
        SearchHit h{.title = clean(str(o, title_key)), .url = str(o, url_key), .snippet = {}};
        for (const auto k : snippet_keys) {
            if (const auto* s = o.if_contains(k); s != nullptr) {
                if (s->is_string() && !s->get_string().empty()) {
                    h.snippet = clean(s->get_string());
                    break;
                }
                if (s->is_array() && !s->get_array().empty() &&
                    s->get_array().front().is_string()) {
                    h.snippet = clean(s->get_array().front().get_string());
                    break;
                }
            }
        }
        if (!h.url.empty()) {
            out.push_back(std::move(h));
        }
    }
    return out;
}

// Backend and status only: the body can echo the request's credential.
std::string api_error(std::string_view who, const HttpResponse& r) {
    return std::format("{}: HTTP {} ({} bytes of body not shown)", who, r.status, r.body.size());
}

bool success(int status) {
    return status >= 200 && status < 300;
}

class DuckDuckGo final : public SearchBackend {
public:
    DuckDuckGo(Http& http, std::chrono::milliseconds backoff) : http_(http), backoff_(backoff) {}

    [[nodiscard]] std::string_view name() const noexcept override { return "duckduckgo"; }

    asio::awaitable<std::expected<std::vector<SearchHit>, std::string>> search(std::string query,
                                                                               int max) override {
        boost::urls::url u("https://html.duckduckgo.com/html/");
        u.params().append({"q", query});
        // As a search typed into DuckDuckGo's own page: same-origin, with its page as referrer.
        auto headers = chrome_headers();
        for (auto& [name, value] : headers) {
            if (name == "Sec-Fetch-Site") {
                value = "same-origin";
            }
        }
        headers.emplace_back("Referer", "https://html.duckduckgo.com/");
        auto wait = backoff_;
        for (int attempt = 0;; ++attempt) {
            auto r = co_await http_.request(
                HttpRequest{.method = "GET", .url = std::string(u.buffer()), .headers = headers});
            if (!r) {
                co_return std::unexpected(std::format("duckduckgo: {}", r.error()));
            }
            if (!duckduckgo_rate_limited(r->status, r->body)) {
                if (!success(r->status)) { // a 3xx is not followed here: it has no results
                    co_return std::unexpected(api_error("duckduckgo", *r));
                }
                auto hits = parse_duckduckgo(r->body);
                if (hits && static_cast<int>(hits->size()) > max) {
                    hits->resize(static_cast<std::size_t>(max));
                }
                co_return hits;
            }
            if (attempt == 2) {
                co_return std::unexpected(std::string(
                    "duckduckgo rate-limited this box; try again later, or set a backend in "
                    "~/.lol/config.toml [search] (searxng = \"https://your-searxng/\", or "
                    "brave/tavily/exa/jina with a key)"));
            }
            asio::steady_timer t(co_await asio::this_coro::executor, wait);
            co_await t.async_wait(asio::use_awaitable);
            wait *= 3;
        }
    }

private:
    Http& http_;
    std::chrono::milliseconds backoff_;
};

// One request → one parser; covers the JSON APIs.
class JsonApi final : public SearchBackend {
public:
    using Build = std::function<HttpRequest(const std::string& query, int max)>;
    using Parse = std::expected<std::vector<SearchHit>, std::string> (*)(std::string_view);

    JsonApi(std::string name, Http& http, Build build, Parse parse)
        : name_(std::move(name)), http_(http), build_(std::move(build)), parse_(parse) {}

    [[nodiscard]] std::string_view name() const noexcept override { return name_; }

    asio::awaitable<std::expected<std::vector<SearchHit>, std::string>> search(std::string query,
                                                                               int max) override {
        auto r = co_await http_.request(build_(query, max));
        if (!r) {
            co_return std::unexpected(std::format("{}: {}", name_, r.error()));
        }
        if (!success(r->status)) {
            co_return std::unexpected(api_error(name_, *r));
        }
        auto hits = parse_(r->body);
        if (hits && static_cast<int>(hits->size()) > max) {
            hits->resize(static_cast<std::size_t>(max));
        }
        co_return hits;
    }

private:
    std::string name_;
    Http& http_;
    Build build_;
    Parse parse_;
};

HttpRequest api_get(const boost::urls::url& u, Headers extra) {
    auto h = api_headers();
    for (auto& kv : extra) {
        h.push_back(std::move(kv));
    }
    return HttpRequest{.method = "GET", .url = std::string(u.buffer()), .headers = std::move(h)};
}

HttpRequest post_json(std::string url, Headers extra, const json::object& body) {
    auto h = api_headers();
    h.emplace_back("Content-Type", "application/json");
    for (auto& kv : extra) {
        h.push_back(std::move(kv));
    }
    return HttpRequest{.method = "POST",
                       .url = std::move(url),
                       .headers = std::move(h),
                       .body = json::serialize(body)};
}

struct Section {
    std::string text;
    std::vector<SearchHit> hits;
    std::string error;
};

asio::awaitable<Section>
one_query(SearchBackend& backend, Semaphore& slots, std::string query, int max) {
    const auto permit = co_await slots.take();
    auto r = co_await backend.search(query, max);
    if (!r) {
        co_return Section{.text = query, .hits = {}, .error = r.error()};
    }
    co_return Section{.text = query, .hits = std::move(*r), .error = {}};
}

} // namespace

asio::awaitable<ToolResult> run_search(const Args& args, Ctx& ctx) {
    SearchBackend* backend = ctx.services.search;
    std::unique_ptr<SearchBackend> fallback;
    if (backend == nullptr) {
        if (ctx.services.http == nullptr) {
            co_return fail("web: no HTTP client in this session");
        }
        fallback =
            std::make_unique<DuckDuckGo>(*ctx.services.http, std::chrono::milliseconds(1500));
        backend = fallback.get();
    }
    const int max =
        args.contains("max")
            ? static_cast<int>(std::clamp<std::int64_t>(args.at("max").as_int64(), 1, 20))
            : 8;
    Semaphore slots(4);
    const auto ex = co_await asio::this_coro::executor;
    using Op = decltype(asio::co_spawn(
        ex, one_query(*backend, slots, std::string(), max), asio::deferred));
    std::vector<Op> ops;
    for (const auto& q : args.at("queries").as_array()) {
        ops.push_back(asio::co_spawn(
            ex, one_query(*backend, slots, std::string(q.as_string()), max), asio::deferred));
    }
    auto [order, errors, sections] =
        co_await asio::experimental::make_parallel_group(std::move(ops))
            .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
    for (const auto& e : errors) {
        if (e) {
            std::rethrow_exception(e);
        }
    }
    std::set<std::string> seen;
    std::string out;
    bool any_ok = false;
    for (const auto& s : sections) {
        out += out.empty() ? "" : "\n\n";
        out += std::format("## {}", s.text);
        if (!s.error.empty()) {
            out += std::format("\nerror: {}", s.error);
            continue;
        }
        any_ok = true;
        int rank = 0;
        for (const auto& h : s.hits) {
            if (!seen.insert(dedupe_key(h.url)).second) {
                continue;
            }
            out += std::format("\n{}. {} · {}", ++rank, h.title.empty() ? h.url : h.title, h.url);
            if (!h.snippet.empty()) {
                out += std::format(" · {}", h.snippet);
            }
        }
        if (rank == 0) {
            out +=
                s.hits.empty() ? "\n(no results)" : "\n(no new results: all already listed above)";
        }
    }
    co_return any_ok ? ok(std::move(out)) : fail(std::move(out));
}

bool duckduckgo_rate_limited(int status, std::string_view body) {
    return status == 202 || status == 429 || body.find("anomaly-modal") != std::string_view::npos ||
           body.find("bots use DuckDuckGo too") != std::string_view::npos;
}

std::expected<std::vector<SearchHit>, std::string> parse_duckduckgo(std::string_view html) {
    const auto doc = parse_html(html);
    std::vector<SearchHit> out;
    const auto is_ad = [](const Node* n) {
        for (const Node* p = n; p != nullptr; p = p->parent) {
            if (p->has_class("result--ad")) {
                return true;
            }
        }
        return false;
    };
    bool skipping = false;
    for (const auto* n : find_all(*doc, "")) {
        if (n->has_class("result__a")) {
            skipping = is_ad(n);
            if (skipping) {
                continue;
            }
            std::string url(n->attr("href"));
            // Only DuckDuckGo's own redirect (//duckduckgo.com/l/?uddg=…) is unwrapped; a result
            // whose real URL carries a uddg parameter is shown as it is.
            if (auto ref = boost::urls::parse_uri_reference(url); ref) {
                const std::string_view host(ref->encoded_host().data(), ref->encoded_host().size());
                const std::string_view path(ref->encoded_path().data(), ref->encoded_path().size());
                const bool redirect = (host.empty() || host == "duckduckgo.com" ||
                                       host.ends_with(".duckduckgo.com")) &&
                                      path.starts_with("/l/");
                if (auto it = ref->params().find("uddg"); redirect && it != ref->params().end()) {
                    url = std::string((*it).value);
                }
            }
            if (url.starts_with("//")) {
                url.insert(0, "https:");
            }
            out.push_back(SearchHit{.title = text_of(*n), .url = std::move(url), .snippet = {}});
        } else if (n->has_class("result__snippet") && !skipping && !out.empty() &&
                   out.back().snippet.empty()) {
            out.back().snippet = clean(text_of(*n));
        }
    }
    // No hit and no results block (nor DuckDuckGo's "No results."): not a results page at all
    // (an undecoded body, a consent page, a new layout), so "zero results" would be a lie.
    if (out.empty() && std::ranges::none_of(find_all(*doc, ""), [](const Node* n) {
            return n->has_class("results") || n->has_class("no-results") ||
                   n->attr("id") == "links";
        })) {
        return std::unexpected(std::format(
            "duckduckgo: no results markup in the page ({} bytes): its format changed or the reply "
            "was not a results page; try again, or set a backend in ~/.lol/config.toml [search] "
            "(searxng = \"https://your-searxng/\", or brave with a key)",
            html.size()));
    }
    return out;
}

std::expected<std::vector<SearchHit>, std::string> parse_searxng(std::string_view body) {
    return hits_at(body, "searxng", {"results"}, "title", "url", {"content"});
}

std::expected<std::vector<SearchHit>, std::string> parse_brave(std::string_view body) {
    return hits_at(
        body, "brave", {"web", "results"}, "title", "url", {"description", "extra_snippets"});
}

std::expected<std::vector<SearchHit>, std::string> parse_tavily(std::string_view body) {
    return hits_at(body, "tavily", {"results"}, "title", "url", {"content"});
}

std::expected<std::vector<SearchHit>, std::string> parse_exa(std::string_view body) {
    return hits_at(body, "exa", {"results"}, "title", "url", {"highlights", "summary", "text"});
}

std::expected<std::vector<SearchHit>, std::string> parse_jina(std::string_view body) {
    return hits_at(body, "jina", {"data"}, "title", "url", {"description", "content"});
}

std::string dedupe_key(std::string_view url) {
    auto u = boost::urls::parse_uri(url);
    if (!u) {
        return std::string(url);
    }
    std::string key;
    std::string scheme(u->scheme());
    std::string host(u->encoded_host());
    std::ranges::transform(
        scheme, scheme.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::ranges::transform(
        host, host.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string path(u->encoded_path());
    while (path.size() > 1 && path.back() == '/') {
        path.pop_back();
    }
    if (path == "/") {
        path.clear();
    }
    key = scheme + "://" + host;
    if (u->has_port()) {
        key += ":" + std::string(u->port());
    }
    key += path;
    if (u->has_query()) {
        key += "?" + std::string(u->encoded_query());
    }
    return key;
}

std::expected<std::unique_ptr<SearchBackend>, std::string>
make_search_backend(const SearchConfig& c, Http& http) {
    const auto need_key = [&c]() -> std::expected<void, std::string> {
        if (c.key.empty()) {
            return std::unexpected(std::format(
                "search backend {} needs a key: [search] {} = \"$ENV_VAR\"", c.backend, c.backend));
        }
        return {};
    };
    if (c.backend == "duckduckgo" || c.backend.empty()) {
        return std::make_unique<DuckDuckGo>(http, c.backoff);
    }
    if (c.backend == "searxng") {
        auto base = boost::urls::parse_uri(c.url);
        // The configured URL is never echoed: its userinfo or query may hold a credential.
        if (!base) {
            return std::unexpected(std::string(
                R"(searxng needs a URL: [search] searxng = "https://your-searxng/" (the one set does not parse))"));
        }
        if (base->has_query() || base->has_fragment()) {
            return std::unexpected(
                std::format("searxng URL must not carry a {}: [search] searxng = "
                            "\"https://your-searxng/\"",
                            base->has_query() ? "query" : "fragment"));
        }
        std::string root(base->buffer());
        while (root.ends_with('/')) {
            root.pop_back();
        }
        return std::make_unique<JsonApi>(
            "searxng",
            http,
            [root](const std::string& q, int) {
                boost::urls::url u(root + "/search");
                u.params().append({"q", q});
                u.params().append({"format", "json"});
                return api_get(u, {});
            },
            &parse_searxng);
    }
    if (auto k = need_key(); !k && (c.backend == "brave" || c.backend == "tavily" ||
                                    c.backend == "exa" || c.backend == "jina")) {
        return std::unexpected(k.error());
    }
    const auto key = c.key;
    if (c.backend == "brave") {
        return std::make_unique<JsonApi>(
            "brave",
            http,
            [key](const std::string& q, int max) {
                boost::urls::url u("https://api.search.brave.com/res/v1/web/search");
                u.params().append({"q", q});
                u.params().append({"count", std::to_string(max)});
                return api_get(u, {{"X-Subscription-Token", key}});
            },
            &parse_brave);
    }
    if (c.backend == "tavily") {
        return std::make_unique<JsonApi>(
            "tavily",
            http,
            [key](const std::string& q, int max) {
                return post_json("https://api.tavily.com/search",
                                 {{"Authorization", "Bearer " + key}},
                                 json::object{{"query", q}, {"max_results", max}});
            },
            &parse_tavily);
    }
    if (c.backend == "exa") {
        return std::make_unique<JsonApi>(
            "exa",
            http,
            [key](const std::string& q, int max) {
                return post_json("https://api.exa.ai/search",
                                 {{"x-api-key", key}},
                                 json::object{{"query", q},
                                              {"numResults", max},
                                              {"contents", json::object{{"highlights", true}}}});
            },
            &parse_exa);
    }
    if (c.backend == "jina") {
        return std::make_unique<JsonApi>(
            "jina",
            http,
            [key](const std::string& q, int) {
                boost::urls::url u("https://s.jina.ai/");
                u.params().append({"q", q});
                return api_get(
                    u, {{"Authorization", "Bearer " + key}, {"X-Respond-With", "no-content"}});
            },
            &parse_jina);
    }
    return std::unexpected(std::format(
        "unknown search backend \"{}\"; use duckduckgo, searxng, brave, tavily, exa or jina",
        c.backend));
}

} // namespace lol::tools::web
