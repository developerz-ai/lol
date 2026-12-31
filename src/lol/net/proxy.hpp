#pragma once

#include "lol/net/url.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace lol::net {

// Reads an environment variable; nullptr when unset. std::getenv fits.
using EnvLookup = std::function<const char*(const char*)>;

// HTTPS_PROXY / HTTP_PROXY / NO_PROXY, each upper case first, then lower case; ALL_PROXY where
// a scheme's own is unset. Unlike
// curl, an upper-case HTTP_PROXY counts too (curl ignores it because of CGI's "httpoxy";
// lol is never a CGI program).
// Default-constructed = direct connections; the app passes from_env(std::getenv)
// so tests stay hermetic whatever the box's environment holds.
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct ProxyConfig {
    std::string https{}; // proxy URL for https:// targets (tunnelled with CONNECT)
    std::string http{};  // proxy URL for http:// targets (absolute-form requests)
    std::string no_proxy{};

    [[nodiscard]] static ProxyConfig from_env(const EnvLookup& env);
};

// NOLINTEND(readability-redundant-member-init)

// The proxy to use for `target`, or nullopt for a direct connection. This machine is always reached
// directly, whatever NO_PROXY says: a proxy elsewhere would look for the server on its own machine,
// and get the key with the request.
// A configured but unparsable proxy URL is an error, never a silent bypass.
[[nodiscard]] std::expected<std::optional<Url>, Error> proxy_for(const ProxyConfig& config,
                                                                 const Url& target);

// NO_PROXY match: comma/space separated entries; `*` matches everything;
// `example.com` and `.example.com` match the host and its subdomains;
// `host:port` matches only that port; IP literals match exactly; `10.0.0.0/8`, `fd00::/8` match
// an IP literal host inside that network.
[[nodiscard]] bool
no_proxy_matches(std::string_view no_proxy, std::string_view host, std::uint16_t port);

} // namespace lol::net
