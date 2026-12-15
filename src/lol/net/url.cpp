#include "lol/net/url.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/system/error_code.hpp>
#include <boost/url/parse.hpp>
#include <boost/url/url.hpp>

#include <algorithm>
#include <cctype>
#include <format>

namespace lol::net {

namespace {

namespace urls = boost::urls;

// The URL with any userinfo replaced by "***": an error message must never carry the
// proxy password, even when the URL failed to parse.
std::string redacted(std::string_view text) {
    const auto scheme_end = text.find("://");
    const std::size_t start = scheme_end == std::string_view::npos ? 0 : scheme_end + 3;
    const auto authority_end = text.find_first_of("/?#", start);
    const auto authority = text.substr(
        start,
        authority_end == std::string_view::npos ? std::string_view::npos : authority_end - start);
    const auto at = authority.rfind('@');
    if (at == std::string_view::npos) {
        return std::string(text);
    }
    return std::format("{}***{}", text.substr(0, start), text.substr(start + at));
}

Error bad_url(std::string_view text, std::string_view why) {
    return make_error(Code::bad_url, std::format("bad URL '{}': {}", redacted(text), why));
}

// A registered name as DNS knows it: letters, digits, '-', '.', '_'. Anything else (a
// percent-decoded control byte, a space, a slash) would corrupt the Host header or request line.
bool valid_host_name(std::string_view host) {
    return std::ranges::all_of(host, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '.' || c == '_';
    });
}

std::string bracketed(const Url& url) {
    return url.host.find(':') == std::string::npos ? url.host : "[" + url.host + "]";
}

} // namespace

std::string Url::origin() const {
    return std::format("{}://{}", tls ? "https" : "http", authority());
}

std::string Url::authority() const {
    return std::format("{}:{}", bracketed(*this), port);
}

std::expected<Url, Error> parse_url(std::string_view text) {
    auto parsed = urls::parse_uri(text);
    if (!parsed) {
        return std::unexpected(bad_url(text, parsed.error().message()));
    }
    const urls::url_view& view = *parsed;
    Url url;
    if (view.scheme_id() == urls::scheme::https) {
        url.tls = true;
    } else if (view.scheme_id() != urls::scheme::http) {
        return std::unexpected(bad_url(text, "only http and https are supported"));
    }
    if (!view.has_authority() || view.encoded_host().empty()) {
        return std::unexpected(bad_url(text, "no host"));
    }
    switch (view.host_type()) {
    case urls::host_type::ipv6:
        url.host = view.host_ipv6_address().to_string();
        break;
    case urls::host_type::ipvfuture:
        return std::unexpected(bad_url(text, "IPvFuture hosts are not supported"));
    case urls::host_type::ipv4:
    case urls::host_type::name:
    case urls::host_type::none:
        url.host = view.host();
        if (!valid_host_name(url.host)) {
            return std::unexpected(bad_url(text, "the host has characters a host name can't"));
        }
        // DNS names are case-insensitive: one spelling keeps one pool key and one origin.
        std::ranges::transform(url.host, url.host.begin(), [](char c) {
            return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        });
        break;
    }
    if (view.has_port()) {
        if (view.port().empty() || view.port_number() == 0) {
            return std::unexpected(bad_url(text, "invalid port"));
        }
        url.port = view.port_number();
    } else {
        url.port = url.tls ? 443 : 80;
    }
    url.target = view.encoded_path().empty() ? "/" : std::string(view.encoded_path());
    if (view.has_query()) {
        url.target += '?';
        url.target += view.encoded_query();
    }
    if (view.has_userinfo()) {
        url.userinfo = view.userinfo();
    }
    return url;
}

std::expected<std::string, Error> join_url(std::string_view base, std::string_view path) {
    if (!path.starts_with('/')) {
        return std::unexpected(bad_url(path, "API path must start with '/'"));
    }
    // Validated before use: Boost.URL's setters throw on a malformed percent escape.
    if (auto ref = urls::parse_relative_ref(path); !ref || ref->has_fragment()) {
        return std::unexpected(
            bad_url(path, ref ? "API path has a fragment" : ref.error().message()));
    }
    auto parsed = urls::parse_uri(base);
    if (!parsed) {
        return std::unexpected(bad_url(base, parsed.error().message()));
    }
    if (!parse_url(base)) {
        return std::unexpected(bad_url(base, "only http and https are supported"));
    }
    urls::url url = *parsed;
    url.remove_fragment();

    std::string_view extra_query;
    if (const auto q = path.find('?'); q != std::string_view::npos) {
        extra_query = path.substr(q + 1);
        path = path.substr(0, q);
    }
    std::string joined(url.encoded_path());
    while (joined.ends_with('/')) {
        joined.pop_back();
    }
    if (joined.ends_with("/v1") && (path == "/v1" || path.starts_with("/v1/"))) {
        path.remove_prefix(3);
    }
    joined += path;
    if (joined.empty()) {
        joined = "/";
    }
    url.set_encoded_path(joined);
    if (!extra_query.empty()) {
        std::string query(url.encoded_query());
        if (!query.empty()) {
            query += '&';
        }
        query += extra_query;
        url.set_encoded_query(query);
    }
    return std::string(url.buffer());
}

std::expected<std::string, Error> resolve_url(std::string_view base, std::string_view reference) {
    auto base_view = urls::parse_uri(base);
    if (!base_view) {
        return std::unexpected(bad_url(base, base_view.error().message()));
    }
    auto ref = urls::parse_uri_reference(reference);
    if (!ref) {
        return std::unexpected(bad_url(reference, ref.error().message()));
    }
    urls::url out;
    if (auto r = urls::resolve(*base_view, *ref, out); !r) {
        return std::unexpected(bad_url(reference, r.error().message()));
    }
    out.remove_fragment();
    return std::string(out.buffer());
}

bool is_ip_literal(std::string_view host) noexcept {
    boost::system::error_code ec;
    (void)boost::asio::ip::make_address(host, ec);
    return !ec;
}

} // namespace lol::net
