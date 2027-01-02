#include "lol/provider/endpoint.hpp"

#include "lol/net/digest.hpp"
#include "lol/net/url.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/string_view.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <ranges>
#include <utility>

namespace lol::provider {

namespace {

constexpr std::array<std::string_view, 3> kDialects{"anthropic", "openai-chat", "openai-responses"};

} // namespace

std::string_view to_string(Dialect dialect) {
    return kDialects.at(std::to_underlying(dialect));
}

std::optional<Dialect> dialect_from_string(std::string_view name) {
    const auto* it = std::ranges::find(kDialects, name);
    if (it == kDialects.end()) {
        return std::nullopt;
    }
    return static_cast<Dialect>(it - kDialects.begin());
}

std::string host_of(std::string_view url) {
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        url.remove_prefix(scheme + 3);
    }
    url = url.substr(0, url.find_first_of("/?#"));
    if (const auto at = url.rfind('@'); at != std::string_view::npos) {
        url.remove_prefix(at + 1);
    }
    if (url.starts_with('[')) { // IPv6 literal keeps its brackets off
        url = url.substr(1, url.find(']') - 1);
    } else if (const auto colon = url.rfind(':'); colon != std::string_view::npos) {
        url = url.substr(0, colon);
    }
    std::string host(url);
    std::ranges::transform(
        host, host.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return host;
}

namespace {

// "v1", "v4", "v1beta", "v2alpha1": an API version path segment.
bool version_segment(std::string_view s) {
    if (s.size() < 2 || s[0] != 'v' || std::isdigit(static_cast<unsigned char>(s[1])) == 0) {
        return false;
    }
    return std::ranges::all_of(s, [](unsigned char c) { return std::isalnum(c) != 0; });
}

} // namespace

std::string api_root(std::string_view base_url) {
    while (base_url.ends_with('/')) {
        base_url.remove_suffix(1);
    }
    // Only the path counts: "https://v1" is a host, not a version.
    const auto scheme = base_url.find("://");
    const auto host_start = scheme == std::string_view::npos ? 0 : scheme + 3;
    const auto path_start = base_url.find('/', host_start);
    if (path_start != std::string_view::npos) {
        // A version anywhere in the path marks an explicit API root ("/v4", "/v1beta/openai").
        auto path = base_url.substr(path_start + 1);
        while (!path.empty()) {
            const auto next = path.find('/');
            if (version_segment(path.substr(0, next))) {
                return std::string{base_url};
            }
            path = next == std::string_view::npos ? std::string_view{} : path.substr(next + 1);
        }
    }
    return std::string{base_url} + "/v1";
}

std::string api_url(std::string_view base_url, std::string_view path) {
    const auto cut = base_url.find_first_of("?#");
    auto query = cut == std::string_view::npos ? std::string_view{} : base_url.substr(cut);
    query = query.substr(0, query.find('#'));
    std::string url = api_root(base_url.substr(0, cut)) + std::string{path};
    if (query.size() > 1) { // "?a=b": joined with the path's own query, if it has one
        url += path.find('?') == std::string_view::npos ? '?' : '&';
        url += query.substr(1);
    }
    return url;
}

namespace {

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(
        a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

// Query parameters whose value is a credential by name: any name containing one of these
// ("client_secret", "x-api-key", "auth_token", "signature", …).
bool secret_name(std::string_view name) {
    static constexpr std::array<std::string_view, 9> kSecret{
        "key", "token", "secret", "sig", "pass", "auth", "credential", "code", "pwd"};
    std::string lowered(name);
    std::ranges::transform(lowered, lowered.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return std::ranges::any_of(
        kSecret, [&](std::string_view s) { return lowered.find(s) != std::string::npos; });
}

// Query parameters that scope an endpoint without being secret: their values may enter the
// cache identity's digest.
bool scoping_name(std::string_view name) {
    static constexpr std::array<std::string_view, 13> kScoping{"namespace",
                                                               "tenant",
                                                               "tenant_id",
                                                               "api-version",
                                                               "api_version",
                                                               "version",
                                                               "region",
                                                               "project",
                                                               "project_id",
                                                               "workspace",
                                                               "org",
                                                               "organization",
                                                               "deployment"};
    return std::ranges::any_of(kScoping, [&](std::string_view s) { return iequals(name, s); });
}

// The response headers fuel.cpp reads (retry_after, rate-limit windows, the server's clock), by
// exact name.
constexpr std::array<std::string_view, 25> kDecisionHeaders{
    "date",
    "retry-after",
    "retry-after-ms",
    "anthropic-ratelimit-requests-limit",
    "anthropic-ratelimit-requests-remaining",
    "anthropic-ratelimit-requests-reset",
    "anthropic-ratelimit-tokens-limit",
    "anthropic-ratelimit-tokens-remaining",
    "anthropic-ratelimit-tokens-reset",
    "anthropic-ratelimit-input-tokens-limit",
    "anthropic-ratelimit-input-tokens-remaining",
    "anthropic-ratelimit-input-tokens-reset",
    "anthropic-ratelimit-output-tokens-limit",
    "anthropic-ratelimit-output-tokens-remaining",
    "anthropic-ratelimit-output-tokens-reset",
    "x-ratelimit-limit-requests",
    "x-ratelimit-remaining-requests",
    "x-ratelimit-reset-requests",
    "x-ratelimit-limit-tokens",
    "x-ratelimit-remaining-tokens",
    "x-ratelimit-reset-tokens",
    "x-ratelimit-limit", // OpenRouter's free models
    "x-ratelimit-remaining",
    "x-ratelimit-reset",
    "x-should-retry",
};

bool is_decision_header(std::string_view name) {
    return std::ranges::any_of(kDecisionHeaders,
                               [&](std::string_view known) { return iequals(name, known); });
}

// A secret this long is matched anywhere, not only as a whole token.
constexpr std::size_t kTokenLike = 8;

// Query values this short ("1", "v2") are not redacted from diagnostics unless named as
// credentials: replacing every standalone "1" would garble every message.
constexpr std::size_t kRedactFrom = 4;

// The value of a decision header in its own format: a number; a duration ("1s", "6m0s",
// "120ms"); an RFC 3339 date for a reset; an HTTP date for Retry-After and Date; a yes or no.
bool well_formed_decision_value(std::string_view name, std::string_view value) {
    constexpr std::size_t kMaxValue = 40;
    if (value.empty() || value.size() > kMaxValue) {
        return false;
    }
    const auto only = [&](std::string_view allowed) {
        return value.find_first_not_of(allowed) == std::string_view::npos;
    };
    constexpr std::string_view kNumber = "0123456789.";
    if (only(kNumber)) {
        return true;
    }
    if (iequals(name, "retry-after") || iequals(name, "date")) { // "Wed, 21 Oct 2015 07:28:00 GMT"
        return value.ends_with(" GMT") && only("0123456789 :,ADFJMNOSTWabcdeghilnoprstuvyGM");
    }
    if (iequals(name, "x-should-retry")) {
        return value == "true" || value == "false";
    }
    std::string lowered(name);
    std::ranges::transform(lowered, lowered.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (lowered.ends_with("-reset") || lowered.find("-reset-") != std::string::npos) {
        return only("0123456789.hms") || only("0123456789-:TZ.+");
    }
    return false;
}

// Calls `f(name, value)` for each "name=value" of a query (without the leading '?').
template <typename F>
void each_param(std::string_view query, F&& f) {
    while (!query.empty()) {
        const auto amp = query.find('&');
        const auto pair = query.substr(0, amp);
        const auto eq = pair.find('=');
        f(pair.substr(0, eq),
          eq == std::string_view::npos ? std::string_view{} : pair.substr(eq + 1));
        query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
    }
}

} // namespace

// Percent-decoding ("%2B" → "+"); a malformed escape is kept as written.
std::string percent_decoded(std::string_view s, bool form) {
    std::string out{};
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        unsigned value = 0;
        if (s[i] == '%' && i + 2 < s.size() &&
            std::from_chars(s.data() + i + 1, s.data() + i + 3, value, 16).ptr ==
                s.data() + i + 3) {
            out += static_cast<char>(value);
            i += 2;
        } else {
            out += form && s[i] == '+' ? ' ' : s[i];
        }
    }
    return out;
}

std::string endpoint_identity(std::string_view base_url) {
    base_url = base_url.substr(0, base_url.find('#'));
    const auto q = base_url.find('?');
    const auto query = q == std::string_view::npos ? std::string_view{} : base_url.substr(q + 1);
    base_url = base_url.substr(0, q);
    std::string_view scheme{};
    if (const auto at = base_url.find("://"); at != std::string_view::npos) {
        scheme = base_url.substr(0, at + 3);
        base_url.remove_prefix(at + 3);
    }
    const auto slash = base_url.find('/');
    auto authority = base_url.substr(0, slash);
    if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
        authority.remove_prefix(at + 1);
    }
    auto path = slash == std::string_view::npos ? std::string_view{} : base_url.substr(slash);
    while (path.ends_with('/')) {
        path.remove_suffix(1);
    }
    std::string out{scheme};
    out += authority;
    out += path;
    // Only a SHA-256 of the query is kept: it tells tenants apart without storing them. Values
    // enter the digest only for parameters known to name a tenant or version; any other
    // parameter (a login code, a credential under an unknown name) adds its name only, so no
    // small-valued secret can be guessed back from the digest.
    std::string hashed{};
    each_param(query, [&](std::string_view name, std::string_view value) {
        hashed += name;
        if (scoping_name(percent_decoded(name))) {
            hashed += '=';
            hashed += value;
        }
        hashed += '&';
    });
    if (!hashed.empty()) {
        const auto digest = net::sha256_of(hashed);
        constexpr std::size_t kKept = 8; // 64 bits: enough to tell one user's endpoints apart
        out += "?#";
        for (std::size_t i = 0; i < kKept; ++i) {
            out += std::format("{:02x}", digest.at(i));
        }
    }
    return out;
}

std::vector<std::string> secrets_of(const Endpoint& endpoint, bool credentials_only) {
    std::vector<std::string> out{};
    const auto add = [&](std::string_view secret) {
        if (!secret.empty()) {
            out.emplace_back(secret);
            // Both decodings: a literal '+' (userinfo, a key) and the form-query space.
            for (const bool form : {false, true}) {
                if (auto decoded = percent_decoded(secret, form);
                    decoded != secret && std::ranges::find(out, decoded) == out.end()) {
                    out.push_back(std::move(decoded));
                }
            }
        }
    };
    add(endpoint.key);
    std::string_view url = endpoint.base_url;
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        const auto authority =
            url.substr(scheme + 3, url.find_first_of("/?#", scheme + 3) - (scheme + 3));
        if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
            // The whole userinfo ("token@host" is a credential too), and the password alone.
            const auto userinfo = authority.substr(0, at);
            add(userinfo);
            if (const auto colon = userinfo.find(':'); colon != std::string_view::npos) {
                add(userinfo.substr(colon + 1));
            }
        }
    }
    // Every query value is kept out of diagnostics: one named as a credential at any length,
    // any other from kRedactFrom characters (a credential may hide under any name).
    if (const auto q = url.find('?'); q != std::string_view::npos) {
        each_param(url.substr(q + 1, url.find('#', q) - q - 1),
                   [&](std::string_view name, std::string_view value) {
                       if (secret_name(percent_decoded(name)) ||
                           (!credentials_only && value.size() >= kRedactFrom)) {
                           add(value);
                       }
                   });
    }
    // The JSON-escaped spelling too: an error body may quote the secret inside a JSON string.
    const auto plain = out.size();
    for (std::size_t i = 0; i < plain; ++i) {
        auto quoted = boost::json::serialize(boost::json::string_view{out[i]});
        auto escaped = quoted.substr(1, quoted.size() - 2);
        if (escaped != out[i]) {
            out.push_back(std::move(escaped));
        }
    }
    return out;
}

std::string redact(std::string text, const Endpoint& endpoint) {
    // JSON may spell a secret with escapes ("\u0041"): a body that parses is re-serialized,
    // which writes plain characters, before the literal match.
    boost::system::error_code ec{};
    if (const auto parsed = boost::json::parse(text, ec); !ec) {
        text = boost::json::serialize(parsed);
    }
    for (const auto& secret : secrets_of(endpoint)) {
        text = redact(std::move(text), secret);
    }
    return text;
}

std::vector<net::Header> decision_headers(std::vector<net::Header> headers,
                                          const Endpoint& endpoint) {
    // Values are never rewritten (a "3600" must stay parseable even if a query value is also
    // "3600"). A header is kept only when its value has the format its name promises (a number,
    // a duration, a date), is not a credential, and holds none of the endpoint's long secrets.
    const auto secrets = secrets_of(endpoint);
    const auto credentials = secrets_of(endpoint, true);
    std::erase_if(headers, [&](const net::Header& h) {
        const bool leaks = std::ranges::any_of(secrets, [&](const std::string& s) {
            return s.size() >= kTokenLike && h.value.find(s) != std::string::npos;
        });
        // A credential (the key, userinfo, a credential-named query value) anywhere in the value,
        // at any length; a short value under another name ("tenant=3600") may be a real delay.
        const bool echoes_key = std::ranges::any_of(credentials, [&](const std::string& c) {
            return h.value.find(c) != std::string::npos;
        });
        return !is_decision_header(h.name) || !well_formed_decision_value(h.name, h.value) ||
               leaks || echoes_key;
    });
    return headers;
}

std::expected<void, Error> check_endpoint(const Endpoint& endpoint) {
    const std::string_view url = endpoint.base_url;
    if (url.starts_with("https://")) {
        return {};
    }
    // Loopback means the address itself, not a name that merely starts with "127.".
    const auto host = host_of(url);
    boost::system::error_code ec{};
    const auto address = boost::asio::ip::make_address(host, ec);
    const bool loopback = host == "localhost" || (!ec && address.is_loopback());
    if (url.starts_with("http://") && loopback) {
        return {};
    }
    Error refused{.kind = ErrorKind::config,
                  .message =
                      std::format("provider \"{}\" must use https:// (plain http is for this "
                                  "machine, and without a key for an address of your own "
                                  "network); the key is never sent in clear text",
                                  endpoint.name),
                  .provider = endpoint.name,
                  .fix = "use https://"};
    if (const auto there = net::parse_url(url); there && !there->tls) {
        constexpr std::uint16_t kFirstFree = 1024; // below it only root listens
        const auto path = there->target.substr(0, there->target.find('?'));
        const auto here = there->port < kFirstFree ? std::uint16_t{8080} : there->port;
        refused.fix += std::format(", or a tunnel: ssh -L {0}:localhost:{1} {2}, then "
                                   "http://localhost:{0}{3} as the url",
                                   here,
                                   there->port,
                                   there->host,
                                   path == "/" ? "" : path);
    }
    return std::unexpected(std::move(refused));
}

namespace {

// Where clouds give a machine's credentials to whoever asks from it, as far as on_own_network()
// would let the address through. From cloud-init's data sources and the clouds' SDKs and docs.
constexpr std::array<std::string_view, 12> kMetadata{
    "169.254.169.254",    // AWS, Google, Azure, Oracle, OpenStack and most others
    "169.254.170.2",      // AWS ECS
    "169.254.170.23",     // AWS EKS
    "169.254.0.23",       // Tencent, as is said: its docs give only a name
    "169.254.42.42",      // Scaleway
    "fd00:ec2::254",      // AWS
    "fd00:ec2::23",       // AWS EKS
    "fd00:c1::a9fe:a9fe", // Oracle
    "fd00:a9fe:a9fe::1",  // Akamai
    "fd00:42::42",        // Scaleway
    "fd20:ce::254",       // Google
    "fe80::a9fe:a9fe",    // OpenStack, Hetzner
};

// As it is written: an address spelled in another way (`0xc0a80114`, one of IPv4 inside IPv6) is a
// name like any other, as `192.168.1.20.example.com` is.
bool on_own_network(const std::string& host) {
    constexpr std::string_view kMdns = ".local";
    boost::system::error_code ec{};
    const auto address = boost::asio::ip::make_address(host, ec);
    if (ec) {
        return host == "host.docker.internal" ||
               (host.ends_with(kMdns) && host.size() > kMdns.size());
    }
    if (std::ranges::any_of(kMetadata, [&address](std::string_view known) {
            return address == boost::asio::ip::make_address(known);
        })) {
        return false;
    }
    if (address.is_v4()) {
        // macOS reads `010.0.0.1` too, which is 8.0.0.1 to who takes the zero for octal.
        if (address.to_string() != host) {
            return false;
        }
        const auto b = address.to_v4().to_bytes();
        return b[0] == 10 || (b[0] == 172 && (b[1] & 0xF0U) == 16) ||
               (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254);
    }
    const auto v6 = address.to_v6();
    return v6.is_link_local() || (v6.to_bytes()[0] & 0xFEU) == 0xFC; // fc00::/7
}

// Whether anything in a query may be a credential: every value, and a word without a name. By its
// name and length, as secrets_of() does for what is shown, one that is sent would slip through.
bool has_value(std::string_view query) {
    return std::ranges::any_of(std::views::split(query, '&'), [](const auto& part) {
        const std::string_view pair{part};
        return !pair.empty() && pair.find('=') != pair.size() - 1;
    });
}

} // namespace

std::expected<void, Error> check_request(const Endpoint& endpoint) {
    auto safe = check_endpoint(endpoint);
    if (safe) {
        return safe;
    }
    // Read as the client reads it, or the two could mean different hosts. Nothing secret anywhere:
    // not in the key, before an @, or in the query.
    const auto there = net::parse_url(endpoint.base_url);
    if (!there || there->tls || !on_own_network(there->host) || !secrets_of(endpoint).empty()) {
        return safe;
    }
    const auto query = there->target.find('?');
    if (query != std::string::npos &&
        has_value(std::string_view{there->target}.substr(query + 1))) {
        return safe;
    }
    return {};
}

std::vector<net::Header> auth_headers(Dialect dialect, std::string_view key, bool bearer) {
    // A keyless gateway refuses any credential, an empty one too: send none.
    if (key.empty()) {
        if (dialect == Dialect::anthropic) {
            return {{"anthropic-version", "2023-06-01"}};
        }
        return {};
    }
    if (dialect == Dialect::anthropic) {
        if (bearer) {
            return {{"authorization", "Bearer " + std::string{key}},
                    {"anthropic-version", "2023-06-01"}};
        }
        return {{"x-api-key", std::string{key}}, {"anthropic-version", "2023-06-01"}};
    }
    return {{"authorization", "Bearer " + std::string{key}}};
}

net::Request http_get(std::string url, std::vector<net::Header> headers) {
    net::Request request;
    request.method = net::Method::get;
    request.url = std::move(url);
    request.headers = std::move(headers);
    request.follow_redirects = check_endpoint({.base_url = request.url}).has_value();
    return request;
}

} // namespace lol::provider
