#pragma once

// MCP over streamable HTTP, through the web::Http seam. Every JSON-RPC message is one POST; the
// answer is a JSON body or an SSE body carrying the response, and what the server asks in it before
// that (a ping) is answered at once, by a POST of its own. The GET push leg is not opened: v1 uses
// tools only, and a list_changed that comes there alone is made up for by asking for the list again
// (Transport::hears_changes).

#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/transport.hpp"

#include <memory>

namespace lol::tools::web {
class Http;
} // namespace lol::tools::web

namespace lol::tools::mcp {

[[nodiscard]] std::shared_ptr<Transport> start_http(web::Http& http, const ServerConfig& config);

// The data payloads of an SSE body, in order (multi-line data joined with '\n').
[[nodiscard]] std::vector<std::string> sse_data(std::string_view body);

} // namespace lol::tools::mcp
