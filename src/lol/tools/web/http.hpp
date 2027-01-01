#pragma once

// The one HTTP seam the tools use (fetch, web_search, MCP over HTTP). The app backs it with
// net::HttpsClient; tests back it with a scripted fake or a local 127.0.0.1:0 server.
// The transport follows redirects unless told not to: fetch follows them itself, so its cookie
// jar applies at every hop. The body comes back decoded (gzip, deflate) and capped.

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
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
    std::size_t max_body = 16UZ * 1024 * 1024;      // decoded, larger → error, never a silent cut
    bool follow_redirects = true;                   // false: a 3xx comes back as the response
    // Asked after each piece, with the body so far: true, and what does not follow at once is not
    // waited for. For an event stream that a server holds open after its answer.
    std::function<bool(std::string_view)> enough{};
};

struct HttpResponse {
    int status = 0;
    Headers headers{};  // as received; names compared case-insensitively
    std::string body{}; // decoded: Content-Encoding (gzip, deflate) removed, header too
    // The body ended where the connection did, and nobody said that this was its end: it may have
    // been cut on the way. Good enough for a page to read, not for a file to keep.
    bool maybe_cut = false;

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
