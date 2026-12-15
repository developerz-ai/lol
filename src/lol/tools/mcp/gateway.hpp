#pragma once

// The MCP gateway (contracts § 9): four constant tools in front of every user MCP server, so a
// connected server never adds its schemas to the tool block.

#include "lol/tools/tool.hpp"

#include <vector>

namespace lol::tools::mcp {

class Manager;

// mcp_list_tools, mcp_describe_tools, mcp_call, mcp_fetch_result, bound to `manager` (which must
// outlive them). Their definitions never depend on what is connected. read_only: mcp_call runs only
// tools the server marks readOnlyHint, and refuses the rest saying why.
[[nodiscard]] std::vector<Tool> gateway_tools(Manager& manager, Tier tier);

} // namespace lol::tools::mcp
