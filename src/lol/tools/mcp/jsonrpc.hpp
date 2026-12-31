#pragma once

// JSON-RPC 2.0 for MCP: message builders, classification of what a server sends, and the
// newline framer for stdio with the 16 MiB per-message cap (an unframed stream must not grow RAM).

#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <boost/system/error_code.hpp>

#include <cstddef>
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

// How deep a server's JSON may nest. Parsing, checking and writing it all recurse per level, on a
// thread's stack that is small in the static build: deeper ends one call, never lol.
inline constexpr std::size_t kMaxJsonDepth = 100;
inline constexpr std::string_view kTooDeep = "the server's reply is nested over 100 levels deep";

// JSON as servers write it. A message that did not parse was a reply that never came, so what JSON
// forbids and servers write all the same is taken: half a UTF-16 pair (JavaScript cuts strings
// there) and a byte that is no UTF-8 become U+FFFD, and a byte order mark is skipped. Past
// kMaxJsonDepth the error is boost::json::error::too_deep.
[[nodiscard]] std::expected<boost::json::value, boost::system::error_code>
parse_json(std::string_view text);

// The integer `id` of a message too deep to parse, read without parsing it.
[[nodiscard]] std::optional<std::int64_t> id_of_deep(std::string_view message);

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

// A message classify() refuses that is a reply all the same: it has an id and no method, but both a
// result and an error, neither, or an error without a code. No better one follows it.
struct BadReply {
    boost::json::value id;
    std::string message; // what it says is wrong, as far as it says it
};

[[nodiscard]] std::optional<BadReply> bad_reply(const boost::json::value& v);

// The integer lol sent as a request's id, also where a server gives it back as `"1"` or `1.0`;
// nullopt for anything else.
[[nodiscard]] std::optional<std::int64_t> id_of(const boost::json::value& id);

// What a call that got no answer adds when one came with an id of no request, the newest being
// `last`; else empty. A text is the server's own and not repeated: it may hold a credential.
[[nodiscard]] std::string strange_answer(const boost::json::value& id, std::int64_t last);

// lol's answer to a request of the server's: a ping is answered, and lol offers nothing else.
[[nodiscard]] boost::json::object reply_to(const Incoming& request);

// Splits a byte stream into lines. A line longer than the cap fails the stream for good.
class LineFramer {
public:
    explicit LineFramer(std::size_t cap = kMaxMessageBytes) : cap_(cap) {}

    [[nodiscard]] std::expected<void, std::string>
    feed(std::string_view bytes, const std::function<void(std::string_view)>& on_line);

    // What came behind the last line break: at the end of the stream a line as well.
    [[nodiscard]] std::string_view rest() const { return partial_; }

private:
    std::size_t cap_;
    std::string partial_;
};

} // namespace lol::tools::mcp
