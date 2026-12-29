// web search (contracts § 3 + § 3a): queries in parallel (max 4 in flight), results deduped by URL
// across queries, ranked `title · url · snippet` per query, with the backend that answered.

#include "lol/tools/web/search.hpp"

#include "lol/tools/mcp/http.hpp"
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
#include <array>
#include <atomic>
#include <cctype>
#include <exception>
#include <format>
#include <functional>
#include <numeric>
#include <set>
#include <utility>

namespace lol::tools::web {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kSnippetMax = 300;
// A search API answers in a second or two: one that says nothing for this long is passed over.
constexpr std::chrono::milliseconds kSilence{10'000};
constexpr std::string_view kDuckDuckGo = "duckduckgo";
constexpr std::string_view kParallel = "parallel";
constexpr std::string_view kRateLimited = "duckduckgo rate-limits this machine";
constexpr std::string_view kAdvice =
    "Try again later, or set your own in ~/.lol/config.toml [search] (url = "
    "\"https://your-searxng/\", or "
    "brave = \"$BRAVE_KEY\"), or export BRAVE_API_KEY, TAVILY_API_KEY, EXA_API_KEY, JINA_API_KEY "
    "or PARALLEL_API_KEY";
// For the model: neither another service nor an edit of the config is its to choose.
constexpr std::string_view kOwnServerAdvice =
    "[search] url keeps the user's queries on their own server, so no other service is asked: do "
    "not search elsewhere, tell the user. The server must run and serve format=json "
    "(search.formats in its settings.yml)";

// The variables each service's own tools read the key from, in the order lol asks the services.
struct KeyVar {
    std::string_view backend;
    std::string_view name;
};

constexpr std::array kKeyVars{
    KeyVar{"brave", "BRAVE_API_KEY"},
    KeyVar{"brave", "BRAVE_SEARCH_API_KEY"},
    KeyVar{"tavily", "TAVILY_API_KEY"},
    KeyVar{"exa", "EXA_API_KEY"},
    KeyVar{"jina", "JINA_API_KEY"},
    KeyVar{kParallel, "PARALLEL_API_KEY"},
};

std::string clip(std::string out) {
    if (out.size() > kSnippetMax) {
        auto cut = kSnippetMax; // never inside a UTF-8 character
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0U) == 0x80U) {
            --cut;
        }
        out.resize(cut);
        out += "…";
    }
    return out;
}

// Some APIs mark the words they found with a tag and escape the text. Any other `<…>` is the text's
// own: `vector<int>`.
std::string clean(std::string_view text) {
    static constexpr std::array<std::string_view, 6> kMarks{
        "b", "br", "em", "mark", "span", "strong"};
    Node out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '<') {
            const auto tag = text.substr(i + 1, 64); // a mark is short
            const auto name = tag.substr(tag.starts_with('/') ? 1UZ : 0UZ);
            const auto end = tag.find('>');
            if (end != std::string_view::npos &&
                std::ranges::contains(kMarks, name.substr(0, name.find_first_of(" />")))) {
                i += end + 1;
                continue;
            }
        }
        out.text.push_back(text[i]);
    }
    out.text = decode_entities(out.text);
    return clip(text_of(out));
}

// `[text](url)` → text, and no heading, quote or table marks: a snippet of a few hundred bytes
// has no room for markdown. Brackets that are no link's stay: `a[i]`.
std::string plain(std::string_view markdown) {
    std::string out;
    out.reserve(markdown.size());
    std::vector<std::size_t> opened; // where in `out` each open '[' is
    for (std::size_t i = 0; i < markdown.size(); ++i) {
        const char c = markdown[i];
        if (c == '\\' && i + 1 < markdown.size() &&
            std::ispunct(static_cast<unsigned char>(markdown[i + 1])) != 0) {
            out.push_back(markdown[++i]);
        } else if (c == ']' && !opened.empty()) {
            const auto at = opened.back();
            opened.pop_back();
            if (!markdown.substr(i + 1).starts_with('(')) {
                out.push_back(c);
                continue;
            }
            out[at] = '\0'; // a link's: dropped below
            int depth = 0;  // a URL may hold parentheses of its own
            do {
                ++i;
                depth += markdown[i] == '(' ? 1 : markdown[i] == ')' ? -1 : 0;
            } while (depth > 0 && i + 1 < markdown.size());
        } else if (c == '\n') {
            out.push_back(' ');
            const auto text = markdown.find_first_not_of(" \t\r\n#>|", i);
            i = (text == std::string_view::npos ? markdown.size() : text) - 1;
        } else if (c != '`' && !(c == '#' && out.empty())) {
            if (c == '[') {
                opened.push_back(out.size());
            }
            out.push_back(c);
        }
    }
    std::erase(out, '\0');
    return clip(std::move(out));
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
hits_in(const json::value& answer,
        std::string_view who,
        std::initializer_list<std::string_view> path,
        std::string_view title_key,
        std::string_view url_key,
        std::initializer_list<std::string_view> snippet_keys,
        std::string (*text_of_snippet)(std::string_view) = &clean) {
    const json::value* cur = &answer;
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
                    h.snippet = text_of_snippet(s->get_string());
                    break;
                }
                if (s->is_array() && !s->get_array().empty() &&
                    s->get_array().front().is_string()) {
                    h.snippet = text_of_snippet(s->get_array().front().get_string());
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

std::expected<std::vector<SearchHit>, std::string>
hits_at(std::string_view body,
        std::string_view who,
        std::initializer_list<std::string_view> path,
        std::string_view title_key,
        std::string_view url_key,
        std::initializer_list<std::string_view> snippet_keys) {
    const auto v = parse_json(body, who);
    if (!v) {
        return std::unexpected(v.error());
    }
    return hits_in(*v, who, path, title_key, url_key, snippet_keys);
}

// Backend and status only: the body can echo the request's credential.
std::string api_error(std::string_view who, const HttpResponse& r) {
    return std::format("{}: HTTP {} ({} bytes of body not shown)", who, r.status, r.body.size());
}

bool success(int status) {
    return status >= 200 && status < 300;
}

std::expected<SearchAnswer, std::string>
answer(std::expected<std::vector<SearchHit>, std::string> hits, std::string_view by, int max) {
    if (!hits) {
        return std::unexpected(std::move(hits.error()));
    }
    if (static_cast<int>(hits->size()) > max) {
        hits->resize(static_cast<std::size_t>(max));
    }
    return SearchAnswer{.hits = std::move(*hits), .by = std::string(by)};
}

class DuckDuckGo final : public SearchBackend {
public:
    explicit DuckDuckGo(Http& http) : http_(http) {}

    [[nodiscard]] std::string_view name() const noexcept override { return kDuckDuckGo; }

    asio::awaitable<std::expected<SearchAnswer, std::string>> search(std::string query,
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
        auto r = co_await http_.request(HttpRequest{.method = "GET",
                                                    .url = std::string(u.buffer()),
                                                    .headers = std::move(headers),
                                                    .idle_timeout = kSilence});
        if (!r) {
            co_return std::unexpected(std::format("duckduckgo: {}", r.error()));
        }
        if (duckduckgo_rate_limited(r->status, r->body)) {
            co_return std::unexpected(std::string(kRateLimited));
        }
        if (!success(r->status)) { // a 3xx is not followed here: it has no results
            co_return std::unexpected(api_error(kDuckDuckGo, *r));
        }
        co_return answer(parse_duckduckgo(r->body), kDuckDuckGo, max);
    }

private:
    Http& http_;
};

// One request → one parser; covers the JSON APIs.
class JsonApi final : public SearchBackend {
public:
    using Build = std::function<HttpRequest(const std::string& query, int max)>;
    using Parse = std::expected<std::vector<SearchHit>, std::string> (*)(std::string_view);

    JsonApi(std::string name, Http& http, Build build, Parse parse)
        : name_(std::move(name)), http_(http), build_(std::move(build)), parse_(parse) {}

    [[nodiscard]] std::string_view name() const noexcept override { return name_; }

    asio::awaitable<std::expected<SearchAnswer, std::string>> search(std::string query,
                                                                     int max) override {
        auto request = build_(query, max);
        request.idle_timeout = kSilence;
        auto r = co_await http_.request(std::move(request));
        if (!r) {
            co_return std::unexpected(std::format("{}: {}", name_, r.error()));
        }
        if (!success(r->status)) {
            co_return std::unexpected(api_error(name_, *r));
        }
        co_return answer(parse_(r->body), name_, max);
    }

private:
    std::string name_;
    Http& http_;
    Build build_;
    Parse parse_;
};

// Asks the backends in turn until one answers. One that failed is asked last for a while, so a
// rate-limited DuckDuckGo costs one refusal, not one per query. Shared by every agent of the
// session, on any thread.
class Chain final : public SearchBackend {
public:
    // `advice`: what to do when nobody answered.
    Chain(std::vector<std::unique_ptr<SearchBackend>> backends,
          const SearchConfig& config,
          std::string_view advice)
        : backends_(std::move(backends))
        , failed_at_(backends_.size())
        , advice_(advice)
        , backoff_(config.backoff)
        , keep_off_(config.keep_off) {
        for (auto& at : failed_at_) {
            at = (Clock::now() - keep_off_).time_since_epoch().count();
        }
    }

    [[nodiscard]] std::string_view name() const noexcept override {
        return backends_.front()->name();
    }

    asio::awaitable<std::expected<SearchAnswer, std::string>> search(std::string query,
                                                                     int max) override {
        std::vector<std::string> failures;
        SearchBackend* limited = nullptr;
        for (const auto i : in_order()) {
            auto r = co_await backends_[i]->search(query, max);
            if (r) {
                r->passed_over = std::move(failures);
                co_return r;
            }
            // The client answers a cancelled request with an error: it says nothing of the backend.
            if ((co_await asio::this_coro::cancellation_state).cancelled() !=
                asio::cancellation_type::none) {
                co_return r;
            }
            failed_at_[i] = Clock::now().time_since_epoch().count();
            if (r.error() == kRateLimited) {
                limited = backends_[i].get();
            }
            failures.push_back(std::move(r.error()));
        }
        // Nobody else can: DuckDuckGo's limit may lift in a few seconds.
        for (auto wait = backoff_; limited != nullptr && wait <= 3 * backoff_; wait *= 3) {
            asio::steady_timer t(co_await asio::this_coro::executor, wait);
            co_await t.async_wait(asio::use_awaitable);
            if (auto r = co_await limited->search(query, max)) {
                r->passed_over = std::move(failures);
                co_return r;
            }
        }
        std::string why;
        for (const auto& f : failures) {
            why += why.empty() ? f : "; " + f;
        }
        co_return std::unexpected(std::format("{}. {}", why, advice_));
    }

private:
    using Clock = std::chrono::steady_clock;

    [[nodiscard]] std::vector<std::size_t> in_order() const {
        const auto recent = (Clock::now() - keep_off_).time_since_epoch().count();
        std::vector<std::size_t> out(backends_.size());
        std::iota(out.begin(), out.end(), 0UZ);
        // Reads each time once: another search may change it meanwhile.
        std::ranges::stable_partition(out, [&](std::size_t i) { return failed_at_[i] <= recent; });
        return out;
    }

    std::vector<std::unique_ptr<SearchBackend>> backends_;
    std::vector<std::atomic<Clock::rep>> failed_at_;
    std::string_view advice_;
    std::chrono::milliseconds backoff_;
    std::chrono::milliseconds keep_off_;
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
    std::expected<SearchAnswer, std::string> answer;
};

asio::awaitable<Section>
one_query(SearchBackend& backend, Semaphore& slots, std::string query, int max) {
    const auto permit = co_await slots.take();
    auto r = co_await backend.search(query, max);
    co_return Section{.text = std::move(query), .answer = std::move(r)};
}

} // namespace

asio::awaitable<ToolResult> run_search(const Args& args, Ctx& ctx) {
    SearchBackend* backend = ctx.services.search;
    std::unique_ptr<SearchBackend> fallback;
    if (backend == nullptr) {
        if (ctx.services.http == nullptr) {
            co_return fail("web: no HTTP client in this session");
        }
        auto made = make_search({}, *ctx.services.http);
        if (!made) {
            co_return fail(std::format("web: {}", made.error()));
        }
        fallback = std::move(*made);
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
    auto awaited = co_await asio::experimental::make_parallel_group(std::move(ops))
                       .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
    auto& [order, errors, sections] = awaited;
    for (const auto& e : errors) {
        if (e) {
            std::rethrow_exception(e);
        }
    }
    std::set<std::string> seen;
    std::set<std::string> passed_over;
    std::string out;
    bool any_ok = false;
    for (const auto& s : sections) {
        out += out.empty() ? "" : "\n\n";
        out += std::format("## {}", s.text);
        if (!s.answer) {
            out += std::format("\nerror: {}", s.answer.error());
            continue;
        }
        any_ok = true;
        out += std::format(" ({})", s.answer->by);
        passed_over.insert(s.answer->passed_over.begin(), s.answer->passed_over.end());
        int rank = 0;
        for (const auto& h : s.answer->hits) {
            if (!seen.insert(dedupe_key(h.url)).second) {
                continue;
            }
            out += std::format("\n{}. {} · {}", ++rank, h.title.empty() ? h.url : h.title, h.url);
            if (!h.snippet.empty()) {
                out += std::format(" · {}", h.snippet);
            }
        }
        if (rank == 0) {
            out += s.answer->hits.empty() ? "\n(no results)"
                                          : "\n(no new results: all already listed above)";
        }
    }
    for (const auto& why : passed_over) {
        out += std::format("\n\nnote: {}: asked another", why);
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
            out.back().snippet = clip(text_of(*n));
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
            "was not a results page",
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

std::expected<std::vector<SearchHit>, std::string> parse_parallel(std::string_view body) {
    std::string event;
    if (!body.starts_with('{')) {
        if (auto events = mcp::sse_data(body); !events.empty()) {
            event = std::move(events.back());
            body = event;
        }
    }
    auto v = parse_json(body, kParallel);
    if (!v) {
        return std::unexpected(std::move(v.error()));
    }
    const auto* result = v->is_object() ? v->get_object().if_contains("result") : nullptr;
    const auto* o = result != nullptr ? result->if_object() : nullptr;
    // A refusal (its own rate limit) is a result too, marked isError; its text is not shown: it
    // is written for the owner of an account there.
    const auto* failed = o != nullptr ? o->if_contains("isError") : nullptr;
    const auto* found = o != nullptr ? o->if_contains("structuredContent") : nullptr;
    if (found == nullptr || (failed != nullptr && failed->is_bool() && failed->get_bool())) {
        return std::unexpected(std::format("{} refused the search", kParallel));
    }
    return hits_in(*found, kParallel, {"results"}, "title", "url", {"excerpts"}, &plain);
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
    if (c.backend == kDuckDuckGo || c.backend.empty()) {
        return std::make_unique<DuckDuckGo>(http);
    }
    if (c.backend == kParallel) {
        return std::make_unique<JsonApi>(
            std::string(kParallel),
            http,
            [key = c.key](const std::string& q, int) {
                auto request = post_json(
                    "https://mcp.parallel.ai/mcp",
                    {},
                    json::object{
                        {"jsonrpc", "2.0"},
                        {"id", 1},
                        {"method", "tools/call"},
                        {"params",
                         json::object{{"name", "web_search"},
                                      {"arguments",
                                       json::object{{"objective", q},
                                                    {"search_queries", json::array{q}}}}}}});
                for (auto& [name, value] : request.headers) {
                    if (name == "Accept") {
                        value = "application/json, text/event-stream"; // MCP asks for both
                    }
                }
                if (!key.empty()) {
                    request.headers.emplace_back("Authorization", "Bearer " + key);
                }
                return request;
            },
            &parse_parallel);
    }
    if (c.backend == "searxng") {
        auto base = boost::urls::parse_uri(c.url);
        // The configured URL is never echoed: its userinfo or query may hold a credential.
        if (!base) {
            return std::unexpected(std::string(
                R"(searxng needs a URL: [search] url = "https://your-searxng/" (the one set does not parse))"));
        }
        if (base->has_query() || base->has_fragment()) {
            return std::unexpected(std::format("searxng URL must not carry a {}: [search] url = "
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
        "unknown search backend \"{}\"; use duckduckgo, searxng, brave, tavily, exa, jina or "
        "parallel",
        c.backend));
}

std::span<const std::string_view> search_key_vars() {
    static constexpr auto kNames = [] {
        std::array<std::string_view, kKeyVars.size()> out{};
        std::ranges::transform(kKeyVars, out.begin(), &KeyVar::name);
        return out;
    }();
    return kNames;
}

std::expected<std::unique_ptr<SearchBackend>, std::string> make_search(const SearchConfig& config,
                                                                       Http& http) {
    auto first = make_search_backend(config, http);
    if (!first) {
        return first;
    }
    std::vector<std::unique_ptr<SearchBackend>> chain;
    chain.push_back(std::move(*first));
    if (config.backend == "searxng") { // often chosen so that queries stay there: nobody else
        return std::make_unique<Chain>(std::move(chain), config, kOwnServerAdvice);
    }
    const auto add = [&](std::string_view backend, std::string key) {
        if (std::ranges::none_of(chain, [&](const auto& b) { return b->name() == backend; })) {
            // Cannot fail: a known backend with what it needs.
            if (auto b = make_search_backend(
                    {.backend = std::string(backend), .key = std::move(key)}, http)) {
                chain.push_back(std::move(*b));
            }
        }
    };
    add(kDuckDuckGo, {});
    for (const auto& var : kKeyVars) {
        if (auto key = config.env ? config.env(var.name) : std::nullopt) {
            add(var.backend, std::move(*key));
        }
    }
    add(kParallel, {});
    return std::make_unique<Chain>(std::move(chain), config, kAdvice);
}

} // namespace lol::tools::web
