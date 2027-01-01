#pragma once

// fetch's engine (contracts § 3a): redirects followed here so the cookie jar applies at every hop,
// one <meta refresh> followed, a 15-minute response cache with singleflight (never for loopback or
// private hosts: what is served there is being worked on), and the parallelism limits (8 in
// flight, 2 per host). One FetchState per session, owned by the fetch tool.

#include "lol/tools/tool.hpp"
#include "lol/tools/web/cookies.hpp"
#include "lol/tools/web/http.hpp"
#include "lol/tools/web/limiter.hpp"
#include "lol/tools/web/look.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace lol::tools::web {

struct Fetched {
    std::string url;       // as asked
    std::string final_url; // after redirects and a meta refresh, without a login
    std::string login{};   // the `user:password` its server was told, as a URL has it; empty: none
    int status = 0;
    std::string content_type{};
    std::string body{};
    bool maybe_cut = false; // HttpResponse::maybe_cut
    int hops = 0;
    std::optional<std::chrono::steady_clock::duration> age{}; // served from the cache: its age
};

// Loopback, private and link-local addresses, `localhost` and names no public DNS serves (one
// label, .local, .internal, .lan, .home.arpa): a dev server, never cached.
[[nodiscard]] bool private_host(std::string_view host);

// A URL as typed in a browser: `docs.example.com/x` is https, `localhost:3000` http, and what no
// URL may hold is encoded (encode_url).
[[nodiscard]] std::string full_url(std::string_view typed);

struct FetchLimits {
    std::chrono::milliseconds ttl{15 * 60 * 1000};
    std::size_t max_cached = 256;
    std::size_t max_cached_bytes = 64UZ * 1024 * 1024; // bodies held across the cache
    std::size_t in_flight = 8;
    std::size_t per_host = 2;
    int max_redirects = 10;
    // For one page: a stream that never ends (server-sent events, a live log) is not waited for.
    std::chrono::milliseconds page{120'000};
    // Where the machine's Chrome is: the fallback for a blocked or script-built page (018).
    std::function<std::filesystem::path()> browser = find_browser;
};

// 403/429/503 with a challenge page, or a tiny page that only says to enable JavaScript. HTML
// alone: JSON or text that mentions a "captcha", or refuses with "access denied", is the answer
// itself.
[[nodiscard]] bool looks_blocked(int status, std::string_view content_type, std::string_view body);

class FetchState {
public:
    explicit FetchState(FetchLimits limits = {}) : limits_(limits), in_flight_(limits.in_flight) {}

    // raw: as a browser gets it, a page's <meta refresh> not followed. Else the site may answer
    // with the page's own Markdown.
    [[nodiscard]] boost::asio::awaitable<std::expected<Fetched, std::string>>
    get(Http& http, std::string url, bool raw = false);

    [[nodiscard]] CookieJar& cookies() noexcept { return jar_; }

    [[nodiscard]] std::size_t cached() const;

    [[nodiscard]] const FetchLimits& limits() const noexcept { return limits_; }

private:
    struct Flight {
        Semaphore gate{0}; // released once when done; each waiter passes it on
        bool done = false;
        bool abandoned = false; // its leader was cancelled: a waiter fetches again
        std::expected<Fetched, std::string> result = std::unexpected(std::string("not fetched"));
        std::chrono::steady_clock::time_point at;
    };

    boost::asio::awaitable<std::expected<Fetched, std::string>>
    shared(Http& http, std::string url, bool raw); // a URL without its fragment, cached
    boost::asio::awaitable<std::expected<Fetched, std::string>>
    fetch(Http& http, std::string url, bool raw);
    std::shared_ptr<Semaphore> host_slots(const std::string& host);
    void finish(const std::string& key,
                const std::shared_ptr<Flight>& flight,
                std::expected<Fetched, std::string> result);
    void abandon(const std::string& key, const std::shared_ptr<Flight>& flight);

    FetchLimits limits_;
    CookieJar jar_;
    Semaphore in_flight_;
    mutable std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Flight>> flights_;
    std::map<std::string, std::shared_ptr<Semaphore>> hosts_;
};

// The web tool on `state` (web_tool() makes its own): tests pass one with a fake browser.
[[nodiscard]] Tool web_tool_on(std::shared_ptr<FetchState> state);

// web with `urls`: every `urls` entry in parallel through `state` (args already validated). A page
// that is blocked, or builds itself with JavaScript, is loaded in the machine's Chrome: one browser
// for the call, launched by the first page that needs it, its tabs side by side.
[[nodiscard]] boost::asio::awaitable<ToolResult>
run_fetch(std::shared_ptr<FetchState> state, const Args& args, Ctx& ctx);

} // namespace lol::tools::web
