#pragma once

// The MCP gateway (contracts § 9): one constant tool in front of every user MCP server, so a
// connected server never adds its schemas to the tool block.

#include "lol/tools/tool.hpp"

namespace lol::tools::mcp {

class Manager;

// `mcp` (list, describe, call, fetch), bound to `manager` (which must outlive it). Its definition
// never depends on what is connected. read_only: call runs only tools the server marks
// readOnlyHint, and refuses the rest saying why.
[[nodiscard]] Tool gateway_tool(Manager& manager, Tier tier);

// Whether these arguments of `mcp` run a server's tool; every other action only reads.
[[nodiscard]] bool is_call(const Args& args);

} // namespace lol::tools::mcp
