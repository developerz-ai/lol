#include "lol/provider/endpoint.hpp"

#include <boost/asio/ip/address.hpp>

#include <algorithm>
#include <array>
#include <cctype>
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

std::string api_root(std::string_view base_url) {
    while (base_url.ends_with('/')) {
        base_url.remove_suffix(1);
    }
    const auto slash = base_url.rfind('/');
    if (slash != std::string_view::npos) {
        const auto last = base_url.substr(slash + 1);
        if (last.size() >= 2 && last[0] == 'v' &&
            std::ranges::all_of(last.substr(1),
                                [](unsigned char c) { return std::isdigit(c) != 0; })) {
            return std::string{base_url};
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

// Query parameters whose value is a credential by name.
bool secret_name(std::string_view name) {
    static constexpr std::array<std::string_view, 9> kSecret{"key",
                                                             "api_key",
                                                             "apikey",
                                                             "api-key",
                                                             "token",
                                                             "access_token",
                                                             "secret",
                                                             "sig",
                                                             "password"};
    return std::ranges::any_of(kSecret, [&](std::string_view s) { return iequals(name, s); });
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
    // Non-secret parameters (a tenant, an API version) tell two endpoints apart; a credential's
    // value never appears.
    char sep = '?';
    each_param(query, [&](std::string_view name, std::string_view value) {
        out += sep;
        out += name;
        out += '=';
        out += secret_name(name) ? std::string_view{"*"} : value;
        sep = '&';
    });
    return out;
}

std::vector<std::string> secrets_of(const Endpoint& endpoint) {
    std::vector<std::string> out{};
    if (!endpoint.key.empty()) {
        out.push_back(endpoint.key);
    }
    std::string_view url = endpoint.base_url;
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        const auto authority =
            url.substr(scheme + 3, url.find_first_of("/?#", scheme + 3) - (scheme + 3));
        if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
            const auto userinfo = authority.substr(0, at);
            if (const auto colon = userinfo.find(':'); colon != std::string_view::npos) {
                out.emplace_back(userinfo.substr(colon + 1));
            }
        }
    }
    if (const auto q = url.find('?'); q != std::string_view::npos) {
        each_param(url.substr(q + 1, url.find('#', q) - q - 1),
                   [&](std::string_view name, std::string_view value) {
                       if (secret_name(name) && !value.empty()) {
                           out.emplace_back(value);
                       }
                   });
    }
    return out;
}

std::string redact(std::string text, const Endpoint& endpoint) {
    for (const auto& secret : secrets_of(endpoint)) {
        text = redact(std::move(text), secret);
    }
    return text;
}

std::vector<net::Header> decision_headers(std::vector<net::Header> headers,
                                          const Endpoint& endpoint) {
    std::erase_if(headers, [](const net::Header& h) {
        std::string name(h.name);
        std::ranges::transform(
            name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return name != "retry-after" && name != "retry-after-ms" &&
               !name.starts_with("x-ratelimit-") && !name.starts_with("anthropic-ratelimit-");
    });
    for (auto& h : headers) {
        h.value = redact(std::move(h.value), endpoint);
    }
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
    return std::unexpected(
        Error{.kind = ErrorKind::config,
              .message = "provider \"" + endpoint.name +
                         "\" must use https:// (plain http is only for a local model on "
                         "localhost); the key is never sent in clear text",
              .provider = endpoint.name});
}

std::vector<net::Header> auth_headers(Dialect dialect, std::string_view key) {
    if (dialect == Dialect::anthropic) {
        return {{"x-api-key", std::string{key}}, {"anthropic-version", "2023-06-01"}};
    }
    return {{"authorization", "Bearer " + std::string{key}}};
}

net::Request http_get(std::string url, std::vector<net::Header> headers) {
    net::Request request;
    request.method = net::Method::get;
    request.url = std::move(url);
    request.headers = std::move(headers);
    return request;
}

} // namespace lol::provider
