#pragma once

// The MCP protocol over one Transport: the handshake (initialize → initialized → every tools/list
// page) under one deadline, tools/call, and result conversion to a ToolResult.

#include "lol/tools/mcp/transport.hpp"
#include "lol/tools/result.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>

#include <array>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::mcp {

inline constexpr std::string_view kProtocol = "2025-06-18";
// Versions this client speaks: the one it asks for, and the previous streamable-HTTP revision a
// server may answer with. Anything else ends the handshake (the spec's "disconnect").
inline constexpr std::array<std::string_view, 2> kSupportedProtocols{"2025-06-18", "2025-03-26"};
// Accepted from a stdio server only (Transport::speaks_first_protocol).
inline constexpr std::string_view kFirstProtocol = "2024-11-05";

struct ToolDef {
    std::string name;
    std::string description;
    boost::json::object input_schema;
    bool read_only = false; // annotations.readOnlyHint: the spill hint, and the read_only tier
};

struct Handshake {
    std::string server_name;
    std::string protocol;
    std::vector<ToolDef> tools;
    std::vector<std::string> dropped; // tools that failed validation, with why
};

// Validates each listed tool on its own; a bad one is dropped (and named), the rest kept. A null
// inputSchema is none given.
[[nodiscard]] std::vector<ToolDef> parse_tools(const boost::json::array& tools,
                                               std::vector<std::string>& dropped);
// Stable key order, so a cached catalog and a live one serialise byte-identically.
[[nodiscard]] std::string serialize_tools(const std::vector<ToolDef>& tools);
[[nodiscard]] std::expected<std::vector<ToolDef>, std::string>
deserialize_tools(std::string_view json_text);

// A tools/call result → text (+ at most one image); isError → is_error. Base64 is kept as given.
// Structured content comes after the text, unless the text says the same.
// With `more`, every image after the first goes there instead of a line saying it was omitted.
[[nodiscard]] ToolResult convert_result(const boost::json::value& result,
                                        std::vector<Image>* more = nullptr);

class Client {
public:
    explicit Client(std::shared_ptr<Transport> transport) : transport_(std::move(transport)) {}

    [[nodiscard]] boost::asio::awaitable<std::expected<Handshake, RpcError>>
    handshake(Clock::time_point deadline);
    // Every page; a repeated cursor is a pagination cycle. A server without the method (one of
    // prompts or resources only) has no tools. A 404 session expiry re-initializes
    // once and retries the list (a list is read-only; a call never is retried).
    [[nodiscard]] boost::asio::awaitable<std::expected<Handshake, RpcError>>
    list_tools(Clock::time_point deadline);
    [[nodiscard]] boost::asio::awaitable<std::expected<boost::json::value, RpcError>>
    call(std::string_view tool, boost::json::object args, Clock::time_point deadline);

    [[nodiscard]] Transport& transport() noexcept { return *transport_; }

private:
    boost::asio::awaitable<std::expected<void, RpcError>> initialize(Clock::time_point deadline);
    boost::asio::awaitable<std::expected<Handshake, RpcError>>
    list_pages(Clock::time_point deadline);

    std::shared_ptr<Transport> transport_;
    std::string server_name_;
    std::string protocol_;
};

} // namespace lol::tools::mcp
