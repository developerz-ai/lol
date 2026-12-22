#pragma once

// web_search backends (contracts § 3a "Search, free by default"): DuckDuckGo's HTML endpoint with
// no key by default; SearXNG (self-hosted JSON API); Brave, Tavily, Exa, Jina with a key; Parallel
// with or without one. make_search() chains them, so one that refuses does not end the search.
// Response parsers are pure and tested on recorded fixtures.

#include "lol/config/env.hpp"
#include "lol/tools/tool.hpp"
#include "lol/tools/web/http.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::web {

struct SearchHit {
    std::string title;
    std::string url;
    std::string snippet;
};

struct SearchAnswer {
    std::vector<SearchHit> hits;
    std::string by; // the backend that answered
    // Why each backend asked before it did not: "duckduckgo rate-limits this machine".
    std::vector<std::string> passed_over{};
};

class SearchBackend {
public:
    SearchBackend() = default;
    SearchBackend(const SearchBackend&) = delete;
    SearchBackend& operator=(const SearchBackend&) = delete;
    SearchBackend(SearchBackend&&) = delete;
    SearchBackend& operator=(SearchBackend&&) = delete;
    virtual ~SearchBackend() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual boost::asio::awaitable<std::expected<SearchAnswer, std::string>>
    search(std::string query, int max) = 0;
};

struct SearchConfig {
    // duckduckgo | searxng | brave | tavily | exa | jina | parallel
    std::string backend = "duckduckgo";
    std::string url{};                       // searxng base URL
    std::string key{};                       // the API key (resolved by config)
    std::chrono::milliseconds backoff{1500}; // duckduckgo rate-limit backoff (then ×3)
    std::chrono::minutes keep_off{10};       // a backend that failed is asked last for this long
    config::EnvLookup env{};                 // where make_search() looks for the others' keys
};

// One backend alone.
[[nodiscard]] std::expected<std::unique_ptr<SearchBackend>, std::string>
make_search_backend(const SearchConfig& config, Http& http);

// The configured backend (DuckDuckGo when none is), then those that can stand in for it when it
// refuses: each whose key is in `config.env`, then Parallel, which needs none. A self-hosted
// SearXNG named in the config stands alone: its queries are not meant for anyone else.
[[nodiscard]] std::expected<std::unique_ptr<SearchBackend>, std::string>
make_search(const SearchConfig& config, Http& http);

// The environment variables make_search() reads a key from (secrets, for the scrubber).
[[nodiscard]] std::span<const std::string_view> search_key_vars();

// The pure halves, one per response format.
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string>
parse_duckduckgo(std::string_view html);
[[nodiscard]] bool duckduckgo_rate_limited(int status, std::string_view body);
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string>
parse_searxng(std::string_view body);
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string> parse_brave(std::string_view body);
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string>
parse_tavily(std::string_view body);
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string> parse_exa(std::string_view body);
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string> parse_jina(std::string_view body);
// The answer of its MCP endpoint's `web_search`: JSON, or one server-sent event holding it.
[[nodiscard]] std::expected<std::vector<SearchHit>, std::string>
parse_parallel(std::string_view body);

// The URL identity used to dedupe results across queries (no fragment, no trailing slash,
// lowercase scheme and host).
[[nodiscard]] std::string dedupe_key(std::string_view url);

// web with `queries`: every entry in parallel (args already validated).
[[nodiscard]] boost::asio::awaitable<ToolResult> run_search(const Args& args, Ctx& ctx);

} // namespace lol::tools::web
