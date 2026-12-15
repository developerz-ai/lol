#pragma once

// web_search backends (contracts § 3a "Search, free by default"): DuckDuckGo's HTML endpoint with
// no key by default; SearXNG (self-hosted JSON API); Brave, Tavily, Exa, Jina with a key. Response
// parsers are pure and tested on recorded fixtures.

#include "lol/tools/tool.hpp"
#include "lol/tools/web/http.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::web {

struct SearchHit {
    std::string title;
    std::string url;
    std::string snippet;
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
    [[nodiscard]] virtual boost::asio::awaitable<std::expected<std::vector<SearchHit>, std::string>>
    search(std::string query, int max) = 0;
};

struct SearchConfig {
    std::string backend = "duckduckgo";      // duckduckgo | searxng | brave | tavily | exa | jina
    std::string url{};                       // searxng base URL
    std::string key{};                       // brave/tavily/exa/jina API key (resolved by config)
    std::chrono::milliseconds backoff{1500}; // duckduckgo rate-limit backoff (then ×3)
};

[[nodiscard]] std::expected<std::unique_ptr<SearchBackend>, std::string>
make_search_backend(const SearchConfig& config, Http& http);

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

// The URL identity used to dedupe results across queries (no fragment, no trailing slash,
// lowercase scheme and host).
[[nodiscard]] std::string dedupe_key(std::string_view url);

// web's search action: every `queries` entry in parallel (args already validated).
[[nodiscard]] boost::asio::awaitable<ToolResult> run_search(const Args& args, Ctx& ctx);

} // namespace lol::tools::web
