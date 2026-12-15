#pragma once

// JSON-RPC 2.0 for MCP: message builders, classification of what a server sends, and the
// newline framer for stdio with the 16 MiB per-message cap (an unframed stream must not grow RAM).

#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace lol::tools::mcp {

inline constexpr std::size_t kMaxMessageBytes = 16UZ * 1024 * 1024;

struct RpcError {
    enum class Kind : std::uint8_t {
        server,          // a JSON-RPC error object from the server
        timeout,         // no answer within the deadline (notifications/cancelled was sent)
        transport,       // the process died / the connection failed / framing broke
        session_expired, // HTTP 404 on a session request
        cancelled,       // the caller cancelled
    };
    Kind kind = Kind::server;
    std::int64_t code = 0;
    std::string message;
};

[[nodiscard]] std::string describe(const RpcError& e);

[[nodiscard]] boost::json::object
make_request(std::int64_t id, std::string_view method, boost::json::value params);
[[nodiscard]] boost::json::object make_notification(std::string_view method,
                                                    boost::json::value params);
[[nodiscard]] boost::json::object make_result(const boost::json::value& id,
                                              boost::json::value result);
[[nodiscard]] boost::json::object
make_error(const boost::json::value& id, std::int64_t code, std::string_view message);

struct Incoming {
    enum class Kind : std::uint8_t { response, notification, request };
    Kind kind = Kind::notification;
    boost::json::value id; // response/request
    std::string method;    // notification/request
    boost::json::value params;
    boost::json::value result;
    std::optional<RpcError> error;
};

// nullopt: not a JSON-RPC 2.0 message (logged and skipped by the transport).
[[nodiscard]] std::optional<Incoming> classify(const boost::json::value& v);

// Integer request ids only (lol sends integers); nullopt for anything else.
[[nodiscard]] std::optional<std::int64_t> id_of(const boost::json::value& id);

// Splits a byte stream into lines. A line longer than the cap fails the stream for good.
class LineFramer {
public:
    explicit LineFramer(std::size_t cap = kMaxMessageBytes) : cap_(cap) {}

    [[nodiscard]] std::expected<void, std::string>
    feed(std::string_view bytes, const std::function<void(std::string_view)>& on_line);

private:
    std::size_t cap_;
    std::string partial_;
};

} // namespace lol::tools::mcp
