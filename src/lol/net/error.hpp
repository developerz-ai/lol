#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace lol::net {

// Contracts § 13 shape (`code`, `message`, `fix`), scoped to the network layer.
enum class Code : std::uint8_t {
    bad_url,            // unparsable or unsupported URL
    resolve,            // DNS lookup failed
    connect,            // no endpoint accepted the TCP connection
    tls,                // handshake failed, including a certificate that nobody vouches for
    trust,              // this machine rules it out: a CA that cannot be loaded, a denied
                        // certificate. The same for as long as this process runs
    timeout,            // connect timeout, or no bytes for the idle timeout
    cancelled,          // the caller's cancellation slot fired
    closed,             // peer closed before a complete response
    protocol,           // malformed HTTP or SSE
    too_many_redirects, // more than the redirect limit
    redirect_refused,   // a non-GET redirected to another origin
    proxy,              // the proxy refused or broke the CONNECT tunnel
    too_large,          // body or SSE event over its limit
};

struct Error {
    Code code{};
    std::string message;
    std::string fix; // a command or config line that fixes it, when known
    // The whole request was on the wire, to this server or to one that redirected it: a server may
    // have worked on it (and billed it).
    bool sent = false;
};

[[nodiscard]] inline Error make_error(Code code, std::string message, std::string fix = {}) {
    return Error{.code = code, .message = std::move(message), .fix = std::move(fix)};
}

[[nodiscard]] constexpr std::string_view to_string(Code code) noexcept {
    switch (code) {
    case Code::bad_url:
        return "bad_url";
    case Code::resolve:
        return "resolve";
    case Code::connect:
        return "connect";
    case Code::tls:
        return "tls";
    case Code::trust:
        return "trust";
    case Code::timeout:
        return "timeout";
    case Code::cancelled:
        return "cancelled";
    case Code::closed:
        return "closed";
    case Code::protocol:
        return "protocol";
    case Code::too_many_redirects:
        return "too_many_redirects";
    case Code::redirect_refused:
        return "redirect_refused";
    case Code::proxy:
        return "proxy";
    case Code::too_large:
        return "too_large";
    }
    return "unknown";
}

} // namespace lol::net
