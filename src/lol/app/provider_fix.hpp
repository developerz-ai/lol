#pragma once

#include "lol/config/config.hpp"
#include "lol/net/proxy.hpp"
#include "lol/net/url.hpp"
#include "lol/provider/error.hpp"

#include <string>
#include <string_view>

namespace lol::app {

// Why a provider gave no list of its models, and what to do about it. No part holds a key value.
struct NoList {
    std::string why;    // the error, without the provider's name
    std::string look;   // what to see to first; may be empty
    std::string change; // the command that gives the provider another key or url; may be empty
    // Another key may cure it. Else the url, the network or the provider is at fault, and asking
    // for the key again would only go round in a circle.
    bool key = false;

    // Both as the one `fix:` line.
    [[nodiscard]] std::string fix() const;
};

// For someone who has just installed lol, so it names the variable or the entry to change. `proxy`:
// what lol's own requests go through.
[[nodiscard]] NoList
no_list(const config::Provider& provider, provider::Error error, const net::ProxyConfig& proxy);

// Scheme, host and port, as one would type them: the scheme's own port left out.
[[nodiscard]] std::string shown_origin(const net::Url& url);

// The command that gives the provider at `url` a new key: `lol connect https://router.example.com
// work`. Without what the url may hold of a credential (userinfo, query).
[[nodiscard]] std::string connect_command(std::string_view url, std::string_view profile = {});

} // namespace lol::app
