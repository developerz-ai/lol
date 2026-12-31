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

    // Orderly shutdown in the spec's order, over by `by` at the latest; leaves no process behind.
    // Called again while the first call still waits, an earlier `by` hurries it.
    [[nodiscard]] virtual boost::asio::awaitable<void> close(Clock::time_point by) = 0;

    // The transport's own windows bound it.
    [[nodiscard]] boost::asio::awaitable<void> close() { return close(Clock::time_point::max()); }

    // The destructor path, no orderly protocol step: ask_to_stop() sends the signal and returns,
    // so that several servers stop side by side; kill_now() blocks until the server is gone, and
    // from `by` on it is killed.
    virtual void ask_to_stop() noexcept = 0;
    virtual void kill_now(Clock::time_point by) noexcept = 0;

    [[nodiscard]] virtual bool alive() const = 0;
    // Why it died, with the stderr tail when there is one ("exit 1; stderr: missing API_KEY").
    [[nodiscard]] virtual std::string diagnostics() const = 0;

    // HTTP: forget the session id before a re-initialize. stdio: nothing to forget.
    virtual void reset_session() {}

    // Whether every notification of the server's arrives. Else its tools may be others than the
    // last list says, and nobody told.
    [[nodiscard]] virtual bool hears_changes() const { return true; }

    // The protocol version initialize negotiated; HTTP sends it on every later request.
    virtual void use_protocol(std::string /*version*/) {}

    // Whether a server on the first protocol version (kFirstProtocol) can be spoken to: over stdio
    // its tools calls are the same; over HTTP it meant the older HTTP+SSE transport.
    [[nodiscard]] virtual bool speaks_first_protocol() const { return true; }
};

} // namespace lol::tools::mcp
