#include "lol/tools/web/cookies.hpp"

#include <boost/url/parse.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <ctime>

namespace lol::tools::web {

namespace {

// RFC 6265bis § 5.6: a cookie lives at most 400 days, whatever Expires or Max-Age say. That also
// keeps every expiry inside the clock's range.
constexpr std::chrono::seconds kMaxLifetime = std::chrono::days(400);

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

bool domain_match(std::string_view host, std::string_view domain) {
    if (host == domain) {
        return true;
    }
    return host.size() > domain.size() && host.ends_with(domain) &&
           host[host.size() - domain.size() - 1] == '.';
}

bool path_match(std::string_view request, std::string_view cookie) {
    if (request == cookie) {
        return true;
    }
    if (!request.starts_with(cookie)) {
        return false;
    }
    return cookie.ends_with('/') || request[cookie.size()] == '/';
}

std::string default_path(std::string_view path) {
    if (path.empty() || path.front() != '/') {
        return "/";
    }
    const auto slash = path.rfind('/');
    return slash == 0 ? std::string("/") : std::string(path.substr(0, slash));
}

template <typename T>
bool to_int(std::string_view s, T& out) {
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}

} // namespace

std::optional<UrlParts> split_url(std::string_view url) {
    auto u = boost::urls::parse_uri(url);
    if (!u) {
        return std::nullopt;
    }
    UrlParts p{.scheme = lower(u->scheme()),
               .host = lower(u->encoded_host()),
               .path = std::string(u->encoded_path())};
    if (p.path.empty()) {
        p.path = "/";
    }
    return p;
}

std::optional<Clock::time_point> parse_http_date(std::string_view text) {
    static constexpr std::array<std::string_view, 12> kMonths{
        "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    // Tokenize on delimiters per RFC 6265 § 5.1.1 and pick day, month, year, time.
    int day = -1;
    int month = -1;
    int year = -1;
    int hh = -1;
    int mm = -1;
    int ss = -1;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isalnum(static_cast<unsigned char>(text[i])) == 0 &&
               text[i] != ':') {
            ++i;
        }
        std::size_t j = i;
        while (j < text.size() &&
               (std::isalnum(static_cast<unsigned char>(text[j])) != 0 || text[j] == ':')) {
            ++j;
        }
        const auto tok = text.substr(i, j - i);
        i = j;
        if (tok.empty()) {
            continue;
        }
        if (hh < 0 && tok.find(':') != std::string_view::npos) {
            const auto a = tok.find(':');
            const auto b = tok.find(':', a + 1);
            if (b != std::string_view::npos && to_int(tok.substr(0, a), hh) &&
                to_int(tok.substr(a + 1, b - a - 1), mm) && to_int(tok.substr(b + 1), ss)) {
                continue;
            }
            hh = -1;
            continue;
        }
        int n = 0;
        if (to_int(tok, n)) {
            if (day < 0 && tok.size() <= 2) {
                day = n;
            } else if (year < 0 && (tok.size() == 4 || tok.size() == 2)) {
                const int century = n < 70 ? 2000 : 1900; // RFC 6265 § 5.1.1 two-digit years
                year = tok.size() == 2 ? century + n : n;
            }
            continue;
        }
        if (month < 0 && tok.size() >= 3) {
            const auto m = lower(tok.substr(0, 3));
            if (const auto it = std::ranges::find(kMonths, m); it != kMonths.end()) {
                month = static_cast<int>(it - kMonths.begin());
            }
        }
    }
    if (day < 1 || day > 31 || month < 0 || year < 1601 || hh < 0 || hh > 23 || mm < 0 || mm > 59 ||
        ss < 0 || ss > 59) {
        return std::nullopt;
    }
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month;
    tm.tm_mday = day;
    tm.tm_hour = hh;
    tm.tm_min = mm;
    tm.tm_sec = ss;
    // Years 1601 and 9999 fit time_t but not the clock's nanosecond count (about 1677..2262):
    // clamp both ends before converting, so a deletion date stays in the past.
    const std::time_t earliest = Clock::to_time_t(Clock::time_point::min()) + 1;
    const std::time_t latest = Clock::to_time_t(Clock::time_point::max());
    return Clock::from_time_t(std::clamp(::timegm(&tm), earliest, latest));
}

std::optional<Cookie>
parse_set_cookie(std::string_view header, const UrlParts& request, Clock::time_point now) {
    auto semi = header.find(';');
    const auto pair = trim(header.substr(0, semi));
    const auto eq = pair.find('=');
    if (eq == std::string_view::npos || eq == 0) {
        return std::nullopt;
    }
    Cookie c{.name = std::string(trim(pair.substr(0, eq))),
             .value = std::string(trim(pair.substr(eq + 1))),
             .domain = request.host,
             .path = default_path(request.path),
             .secure = false,
             .expires = std::nullopt,
             .created = now};
    if (c.value.size() >= 2 && c.value.front() == '"' && c.value.back() == '"') {
        c.value = c.value.substr(1, c.value.size() - 2);
    }
    std::optional<Clock::time_point> max_age;
    std::optional<Clock::time_point> expires;
    while (semi != std::string_view::npos) {
        const auto next = header.find(';', semi + 1);
        const auto attr = trim(header.substr(
            semi + 1, next == std::string_view::npos ? std::string_view::npos : next - semi - 1));
        semi = next;
        const auto aeq = attr.find('=');
        const auto key = lower(trim(attr.substr(0, aeq)));
        const auto val =
            aeq == std::string_view::npos ? std::string_view{} : trim(attr.substr(aeq + 1));
        if (key == "domain" && !val.empty()) {
            auto d = lower(val);
            if (d.front() == '.') {
                d.erase(0, 1);
            }
            // Refuse a domain that does not cover the host, or a bare TLD ("com").
            if (!domain_match(request.host, d) ||
                (d.find('.') == std::string::npos && d != request.host)) {
                return std::nullopt;
            }
            // Without a public suffix list "co.uk" and "github.io" cannot be told from
            // "example.com", so a Domain never widens a cookie: it stays host-only and can never
            // reach another site under a shared suffix.
        } else if (key == "path" && !val.empty() && val.front() == '/') {
            c.path = std::string(val);
        } else if (key == "secure") {
            c.secure = true;
        } else if (key == "max-age") {
            long long secs = 0;
            if (to_int(val, secs)) {
                max_age = secs <= 0 ? Clock::time_point::min()
                                    : now + std::min(std::chrono::seconds(secs), kMaxLifetime);
            }
        } else if (key == "expires") {
            expires = parse_http_date(val);
        }
    }
    c.expires = max_age ? max_age : expires;
    if (c.expires && *c.expires > now + kMaxLifetime) {
        c.expires = now + kMaxLifetime;
    }
    return c;
}

void CookieJar::store(std::string_view request_url,
                      const std::vector<std::string>& set_cookie,
                      Clock::time_point now) {
    const auto req = split_url(request_url);
    if (!req) {
        return;
    }
    const std::scoped_lock lock(mutex_);
    for (const auto& h : set_cookie) {
        auto c = parse_set_cookie(h, *req, now);
        if (!c) {
            continue;
        }
        std::erase_if(cookies_, [&](const Cookie& have) {
            return have.name == c->name && have.domain == c->domain && have.path == c->path;
        });
        if (c->expires && *c->expires <= now) {
            continue; // an expiry in the past deletes
        }
        cookies_.push_back(std::move(*c));
    }
    std::erase_if(cookies_, [now](const Cookie& c) { return c.expires && *c.expires <= now; });
    if (cookies_.size() > kMaxCookies) {
        std::ranges::sort(cookies_, {}, &Cookie::created);
        cookies_.erase(cookies_.begin(),
                       cookies_.begin() +
                           static_cast<std::ptrdiff_t>(cookies_.size() - kMaxCookies));
    }
}

std::string CookieJar::header_for(std::string_view url, Clock::time_point now) const {
    const auto req = split_url(url);
    if (!req) {
        return {};
    }
    std::vector<const Cookie*> hits;
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& c : cookies_) {
            if (c.expires && *c.expires <= now) {
                continue;
            }
            if (req->host != c.domain || !path_match(req->path, c.path) ||
                (c.secure && req->scheme != "https")) {
                continue;
            }
            hits.push_back(&c);
        }
        // Longer paths first, then older first (RFC 6265 § 5.4).
        std::ranges::stable_sort(hits, [](const Cookie* a, const Cookie* b) {
            if (a->path.size() != b->path.size()) {
                return a->path.size() > b->path.size();
            }
            return a->created < b->created;
        });
        std::string out;
        for (const auto* c : hits) {
            out += out.empty() ? "" : "; ";
            out += c->name;
            out += '=';
            out += c->value;
        }
        return out;
    }
}

std::size_t CookieJar::size() const {
    const std::scoped_lock lock(mutex_);
    return cookies_.size();
}

} // namespace lol::tools::web
