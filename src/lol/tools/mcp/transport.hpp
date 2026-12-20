#pragma once

// One connection to an MCP server, stdio or streamable HTTP. All calls happen on the owning
// Manager's strand; a transport is never shared across strands.

#include "lol/tools/mcp/jsonrpc.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <chrono>
#include <expected>
#include <functional>
#include <string>

namespace lol::tools::mcp {

using Clock = std::chrono::steady_clock;
using NotificationFn =
    std::function<void(const std::string& method, const boost::json::value& params)>;

class Transport {
public:
    Transport() = default;
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    Transport(Transport&&) = delete;
    Transport& operator=(Transport&&) = delete;
    virtual ~Transport() = default;

    // Sends a request and waits for the matching response until `deadline`. On a timeout or a
    // cancellation `notifications/cancelled` is sent so the server can stop working.
    [[nodiscard]] virtual boost::asio::awaitable<std::expected<boost::json::value, RpcError>>
    request(std::string method, boost::json::value params, Clock::time_point deadline) = 0;
    // Sends a notification; bounded by `deadline` (the handshake's, so a stalled
    // notifications/initialized cannot outlive the connect budget).
    [[nodiscard]] virtual boost::asio::awaitable<std::expected<void, RpcError>>
    notify(std::string method, boost::json::value params, Clock::time_point deadline) = 0;
    virtual void on_notification(NotificationFn fn) = 0;

    // Orderly shutdown in the spec's order; bounded; leaves no process behind.
    [[nodiscard]] virtual boost::asio::awaitable<void> close() = 0;
    // The destructor path: blocking, bounded, no orderly protocol step.
    virtual void kill_now() noexcept = 0;

    [[nodiscard]] virtual bool alive() const = 0;
    // Why it died, with the stderr tail when there is one ("exit 1; stderr: missing API_KEY").
    [[nodiscard]] virtual std::string diagnostics() const = 0;

    // HTTP: forget the session id before a re-initialize. stdio: nothing to forget.
    virtual void reset_session() {}

    // The protocol version initialize negotiated; HTTP sends it on every later request.
    virtual void use_protocol(std::string /*version*/) {}

    // Whether a server on the first protocol version (kFirstProtocol) can be spoken to: over stdio
    // its tools calls are the same; over HTTP it meant the older HTTP+SSE transport.
    [[nodiscard]] virtual bool speaks_first_protocol() const { return true; }
};

} // namespace lol::tools::mcp
