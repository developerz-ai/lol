#include "lol/provider/endpoint.hpp"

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
    const auto query = cut == std::string_view::npos ? std::string_view{} : base_url.substr(cut);
    std::string url = api_root(base_url.substr(0, cut)) + std::string{path};
    if (query.starts_with('?')) {
        url += query.substr(0, query.find('#'));
    }
    return url;
}

std::string endpoint_identity(std::string_view base_url) {
    base_url = base_url.substr(0, base_url.find_first_of("?#"));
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
    return out;
}

std::expected<void, Error> check_endpoint(const Endpoint& endpoint) {
    const std::string_view url = endpoint.base_url;
    if (url.starts_with("https://")) {
        return {};
    }
    const auto host = host_of(url);
    const bool loopback = host == "localhost" || host == "::1" || host.starts_with("127.");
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
