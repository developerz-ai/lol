#pragma once

// The one HTTP seam the tools use (fetch, web_search, MCP over HTTP). The app backs it with
// net::HttpsClient; tests back it with a scripted fake or a local 127.0.0.1:0 server.
// Redirects are NOT followed here: fetch follows them itself so cookies apply at every hop.

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace lol::tools::web {

using Headers = std::vector<std::pair<std::string, std::string>>; // order kept (Chrome's order)

struct HttpRequest {
    std::string method = "GET";
    std::string url{};
    Headers headers{};
    std::string body{};
    std::chrono::milliseconds idle_timeout{30'000}; // no bytes for this long → error
    std::size_t max_body = 16UZ * 1024 * 1024;      // larger → error, never a silent cut
};

struct HttpResponse {
    int status = 0;
    Headers headers{};  // as received; names compared case-insensitively
    std::string body{}; // decoded (gzip/deflate/br removed)

    [[nodiscard]] std::string header(std::string_view name) const;
    [[nodiscard]] std::vector<std::string> headers_named(std::string_view name) const;
};

class Http {
public:
    Http() = default;
    Http(const Http&) = delete;
    Http& operator=(const Http&) = delete;
    Http(Http&&) = delete;
    Http& operator=(Http&&) = delete;
    virtual ~Http() = default;

    // A transport error (DNS, connect, TLS, timeout) is the error string; any HTTP status is a
    // response.
    [[nodiscard]] virtual boost::asio::awaitable<std::expected<HttpResponse, std::string>>
    request(HttpRequest req) = 0;
};

} // namespace lol::tools::web
