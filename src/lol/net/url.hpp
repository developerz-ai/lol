#pragma once

#include "lol/net/error.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace lol::net {

// An http(s) URL split into what a connection and a request line need.
struct Url {
    bool tls = false;
    std::string host; // IPv6 literals without brackets
    std::uint16_t port = 0;
    std::string target;   // path + query, "/" when empty; never the fragment
    std::string userinfo; // percent-decoded "user:password"; used for proxy auth only

    // "https://host:port" (IPv6 bracketed): the redirect/credential boundary.
    [[nodiscard]] std::string origin() const;
    // "host:port" (IPv6 bracketed): CONNECT target and Host header form.
    [[nodiscard]] std::string authority() const;
};

[[nodiscard]] std::expected<Url, Error> parse_url(std::string_view text);

// Base URL + API path, the way provider configs need it:
//   join_url("https://api.x.com/v1", "/chat/completions") -> ".../v1/chat/completions"
//   join_url("https://api.x.com/v1/", "/v1/messages")     -> ".../v1/messages"  (no "/v1/v1")
//   join_url("https://h/x?api-version=1", "/m?a=b")       -> "https://h/x/m?api-version=1&a=b"
// `path` must start with '/'.
[[nodiscard]] std::expected<std::string, Error> join_url(std::string_view base,
                                                         std::string_view path);

// RFC 3986 reference resolution, for `Location` headers.
[[nodiscard]] std::expected<std::string, Error> resolve_url(std::string_view base,
                                                            std::string_view reference);

[[nodiscard]] bool is_ip_literal(std::string_view host) noexcept;

} // namespace lol::net
