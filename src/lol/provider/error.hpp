#pragma once

// Why a provider call failed, with what the router needs to decide: retry, fail over, park, or
// surface.

#include "lol/net/https_client.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::provider {

enum class ErrorKind : std::uint8_t {
    transport, // no response: DNS, connect, TLS, reset, idle timeout
    cancelled, // the turn's cancellation signal fired
    http,      // a non-2xx response; `status` and `body` hold it
    stream,    // an error event inside a 2xx stream
    truncated, // the body ended without a stop
    config,    // nothing to call (empty model list, mixed profiles)
    store,     // lol.db could not be read or written
};

struct Error {
    ErrorKind kind = ErrorKind::transport;
    int status = 0;
    std::string message{};
    std::string body{};
    std::vector<net::Header> headers{};
    bool output_started = false; // a byte of model output already reached the caller
    std::string provider{};
    std::string model{};
};

[[nodiscard]] std::string_view to_string(ErrorKind kind);

// 429/500/502/503/504/529, connect-level failures and a stream cut before any output.
[[nodiscard]] bool is_retryable(const Error& error);

// The same call can work elsewhere: auth, payment, not-found, plus everything retryable.
[[nodiscard]] bool can_fail_over(const Error& error);

// "mar/glm-5.4: 402 http — out of credits (credits_exhausted)": one line for the user, with the
// provider's own message and code taken out of its JSON body, control characters removed, cut to
// 300 bytes.
[[nodiscard]] std::string describe(const Error& error);

// Replaces `secret` with "[redacted]": everywhere when 8 characters or longer, as a standalone
// token when shorter. Bodies and headers a provider sends back may echo the key; every Error
// built from a response goes through redact(text, endpoint) before it leaves the provider layer.
[[nodiscard]] std::string redact(std::string text, std::string_view secret);

} // namespace lol::provider
