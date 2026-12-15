#pragma once

// A cookie jar per session (contracts § 3a): Set-Cookie honoured across redirects and later
// fetches. RFC 6265 subset: Path, Expires, Max-Age (capped at 400 days), Secure. A Domain
// attribute is validated but never widens a cookie past its host: there is no public suffix
// list, so every cookie is host-only.
// Thread-safe; bounded (oldest cookies go first past kMaxCookies).

#include <chrono>
#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::web {

using Clock = std::chrono::system_clock;

struct Cookie {
    std::string name;
    std::string value;
    std::string domain; // the host that set it, lowercase: the only host it is sent to
    std::string path;
    bool secure = false;
    std::optional<Clock::time_point> expires; // nullopt: a session cookie
    Clock::time_point created;
};

struct UrlParts {
    std::string scheme; // lowercase
    std::string host;   // lowercase
    std::string path;   // "/" when empty
};

[[nodiscard]] std::optional<UrlParts> split_url(std::string_view url);

// One Set-Cookie header as seen from request_url; nullopt when malformed or the Domain attribute
// does not cover the request host.
[[nodiscard]] std::optional<Cookie>
parse_set_cookie(std::string_view header, const UrlParts& request, Clock::time_point now);

// "Wed, 21 Oct 2015 07:28:00 GMT" (and the common "-"-separated variant).
[[nodiscard]] std::optional<Clock::time_point> parse_http_date(std::string_view text);

class CookieJar {
public:
    static constexpr std::size_t kMaxCookies = 1000;

    void store(std::string_view request_url,
               const std::vector<std::string>& set_cookie,
               Clock::time_point now = Clock::now());
    // The Cookie header value for a request to url ("" when none apply).
    [[nodiscard]] std::string header_for(std::string_view url,
                                         Clock::time_point now = Clock::now()) const;
    [[nodiscard]] std::size_t size() const;

private:
    mutable std::mutex mutex_;
    std::vector<Cookie> cookies_;
};

} // namespace lol::tools::web
