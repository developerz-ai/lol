#pragma once

// fetch's engine (contracts § 3a): redirects followed here so the cookie jar applies at every hop,
// one <meta refresh> followed, a 15-minute response cache with singleflight, and the parallelism
// limits (8 in flight, 2 per host). One FetchState per session, owned by the fetch tool.

#include "lol/tools/tool.hpp"
#include "lol/tools/web/cookies.hpp"
#include "lol/tools/web/http.hpp"
#include "lol/tools/web/limiter.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace lol::tools::web {

struct Fetched {
    std::string url;       // as asked
    std::string final_url; // after redirects and a meta refresh
    int status = 0;
    std::string content_type{};
    std::string body{};
    int hops = 0;
};

struct FetchLimits {
    std::chrono::milliseconds ttl{15 * 60 * 1000};
    std::size_t max_cached = 256;
    std::size_t max_cached_bytes = 64UZ * 1024 * 1024; // bodies held across the cache
    std::size_t in_flight = 8;
    std::size_t per_host = 2;
    int max_redirects = 10;
};

// 403/429/503 with a challenge page, or a tiny HTML page that only says to enable JavaScript (a
// JSON or text 200 that mentions "captcha" is content, not a challenge).
[[nodiscard]] bool looks_blocked(int status, std::string_view content_type, std::string_view body);

class FetchState {
public:
    explicit FetchState(FetchLimits limits = {}) : limits_(limits), in_flight_(limits.in_flight) {}

    [[nodiscard]] boost::asio::awaitable<std::expected<Fetched, std::string>> get(Http& http,
                                                                                  std::string url);

    [[nodiscard]] CookieJar& cookies() noexcept { return jar_; }

    [[nodiscard]] std::size_t cached() const;

private:
    struct Flight {
        Semaphore gate{0}; // released once when done; each waiter passes it on
        bool done = false;
        std::expected<Fetched, std::string> result = std::unexpected(std::string("not fetched"));
        std::chrono::steady_clock::time_point at;
    };

    boost::asio::awaitable<std::expected<Fetched, std::string>> fetch(Http& http, std::string url);
    std::shared_ptr<Semaphore> host_slots(const std::string& host);
    void finish(const std::string& url,
                const std::shared_ptr<Flight>& flight,
                std::expected<Fetched, std::string> result);

    FetchLimits limits_;
    CookieJar jar_;
    Semaphore in_flight_;
    mutable std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Flight>> flights_;
    std::map<std::string, std::shared_ptr<Semaphore>> hosts_;
};

// web's fetch action: every `urls` entry in parallel through `state` (args already validated).
[[nodiscard]] boost::asio::awaitable<ToolResult>
run_fetch(std::shared_ptr<FetchState> state, const Args& args, Ctx& ctx);

} // namespace lol::tools::web
