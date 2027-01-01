#include "lol/net/proxy.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <utility>

namespace lol::net {

namespace {

std::string first_set(const EnvLookup& env, const char* upper, const char* lower) {
    for (const char* name : {upper, lower}) {
        if (const char* value = env(name); value != nullptr && *value != '\0') {
            return value;
        }
    }
    return {};
}

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

bool host_matches(std::string_view pattern, std::string_view host) {
    if (pattern.starts_with('.')) {
        pattern.remove_prefix(1);
    }
    if (pattern.starts_with('[') && pattern.ends_with(']')) {
        pattern = pattern.substr(1, pattern.size() - 2);
    }
    if (iequals(pattern, host)) {
        return true;
    }
    return host.size() > pattern.size() && host[host.size() - pattern.size() - 1] == '.' &&
           iequals(host.substr(host.size() - pattern.size()), pattern);
}

// Compares IP literals by value: "[0:0:0:0:0:0:0:1]" and "::1" are one address.
bool same_address(std::string_view entry, std::string_view host) {
    if (entry.starts_with('[') && entry.ends_with(']')) {
        entry = entry.substr(1, entry.size() - 2);
    }
    boost::system::error_code ec;
    const auto a = boost::asio::ip::make_address(entry, ec);
    if (ec) {
        return false;
    }
    const auto b = boost::asio::ip::make_address(host, ec);
    return !ec && a == b;
}

// "10.0.0.0/8", "fd00::/8": `host`, an IP literal, lies in that network.
bool in_network(std::string_view entry, std::string_view host) {
    const auto slash = entry.find('/');
    if (slash == std::string_view::npos) {
        return false;
    }
    auto net_text = entry.substr(0, slash);
    if (net_text.starts_with('[') && net_text.ends_with(']')) {
        net_text = net_text.substr(1, net_text.size() - 2);
    }
    const auto bits_text = entry.substr(slash + 1);
    unsigned bits = 0;
    const auto [ptr, ec] =
        std::from_chars(bits_text.data(), bits_text.data() + bits_text.size(), bits);
    if (ec != std::errc{} || ptr != bits_text.data() + bits_text.size()) {
        return false;
    }
    boost::system::error_code error;
    auto network = boost::asio::ip::make_address(net_text, error);
    if (error) {
        return false;
    }
    auto address = boost::asio::ip::make_address(host, error);
    if (error) {
        return false;
    }
    if (network.is_v4() != address.is_v4()) {
        return false;
    }
    // The first `bits` bits agree, compared byte by byte (4 or 16 bytes).
    const auto same_prefix = [bits](const auto& a, const auto& b) {
        if (bits > a.size() * 8) {
            return false;
        }
        for (unsigned i = 0; i < bits; ++i) {
            const unsigned mask = 0x80U >> (i % 8);
            if ((a.at(i / 8) & mask) != (b.at(i / 8) & mask)) {
                return false;
            }
        }
        return true;
    };
    return network.is_v4() ? same_prefix(network.to_v4().to_bytes(), address.to_v4().to_bytes())
                           : same_prefix(network.to_v6().to_bytes(), address.to_v6().to_bytes());
}

// "host", "host:port", "v6", "[v6]" or "[v6]:port" → host and port (0 = any).
// nullopt when the port is not a number.
std::optional<std::pair<std::string_view, std::uint16_t>> split_port(std::string_view entry) {
    std::size_t colon = std::string_view::npos;
    if (entry.starts_with('[')) {
        const auto close = entry.find(']');
        if (close != std::string_view::npos && close + 1 < entry.size() &&
            entry[close + 1] == ':') {
            colon = close + 1;
        }
    } else if (entry.find(':') == entry.rfind(':')) { // a bare IPv6 literal has several
        colon = entry.find(':');
    }
    if (colon == std::string_view::npos) {
        return std::pair{entry, std::uint16_t{0}};
    }
    std::uint16_t port = 0;
    const auto digits = entry.substr(colon + 1);
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
    if (ec != std::errc{} || ptr != digits.data() + digits.size() || port == 0) {
        return std::nullopt;
    }
    return std::pair{entry.substr(0, colon), port};
}

// `localhost`, a name under it, a loopback address, or `0.0.0.0`, which a client reaches its own
// machine by.
bool this_machine(std::string_view host) {
    if (host.ends_with('.')) {
        host.remove_suffix(1);
    }
    boost::system::error_code ec;
    const auto address = boost::asio::ip::make_address(host, ec);
    if (ec) {
        return host_matches("localhost", host);
    }
    if (address.is_v6() && address.to_v6().is_v4_mapped()) {
        return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, address.to_v6())
            .is_loopback();
    }
    return address.is_loopback() || address.is_unspecified();
}

} // namespace

ProxyConfig ProxyConfig::from_env(const EnvLookup& env) {
    // ALL_PROXY stands in for a scheme's own variable when that one is unset (curl's order).
    const auto all = first_set(env, "ALL_PROXY", "all_proxy");
    const auto or_all = [&all](std::string own) { return own.empty() ? all : own; };
    return {
        .https = or_all(first_set(env, "HTTPS_PROXY", "https_proxy")),
        .http = or_all(first_set(env, "HTTP_PROXY", "http_proxy")),
        .no_proxy = first_set(env, "NO_PROXY", "no_proxy"),
    };
}

bool no_proxy_matches(std::string_view no_proxy, std::string_view host, std::uint16_t port) {
    std::size_t pos = 0;
    while (pos < no_proxy.size()) {
        const auto end = no_proxy.find_first_of(", ", pos);
        auto entry = no_proxy.substr(pos, end == std::string_view::npos ? end : end - pos);
        pos = end == std::string_view::npos ? no_proxy.size() : end + 1;
        if (entry.empty()) {
            continue;
        }
        if (entry == "*") {
            return true;
        }
        if (entry.find('/') != std::string_view::npos) {
            if (is_ip_literal(host) && in_network(entry, host)) {
                return true;
            }
            continue;
        }
        const auto split = split_port(entry);
        if (!split || (split->second != 0 && split->second != port)) {
            continue;
        }
        entry = split->first;
        if (is_ip_literal(host)) {
            if (same_address(entry, host)) {
                return true;
            }
            continue;
        }
        if (host_matches(entry, host)) {
            return true;
        }
    }
    return false;
}

std::expected<std::optional<Url>, Error> proxy_for(const ProxyConfig& config, const Url& target) {
    const std::string& raw = target.tls ? config.https : config.http;
    if (raw.empty() || this_machine(target.host) ||
        no_proxy_matches(config.no_proxy, target.host, target.port)) {
        return std::optional<Url>{};
    }
    // curl accepts "host:port" without a scheme; so do we.
    auto proxy = parse_url(raw.find("://") == std::string::npos ? "http://" + raw : raw);
    if (!proxy) {
        return std::unexpected(
            make_error(Code::proxy,
                       "bad proxy URL in " +
                           std::string(target.tls ? "HTTPS_PROXY (or ALL_PROXY)"
                                                  : "HTTP_PROXY (or ALL_PROXY)") +
                           ": " + proxy.error().message,
                       "unset it or set it to http://host:port"));
    }
    if (proxy->tls) {
        return std::unexpected(
            make_error(Code::proxy,
                       "https:// proxies are not supported",
                       "use the proxy's http:// address; the tunnel is still TLS"));
    }
    return std::optional<Url>{std::move(*proxy)};
}

} // namespace lol::net
