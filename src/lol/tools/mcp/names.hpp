#pragma once

// Wire names for MCP tools (contracts § 9, research mcp-fs-tricks MCP 15-16):
// `mcp__<server>__<tool>`, only [A-Za-z0-9_-], at most 64 chars. A segment that had to be cleaned
// or shortened gets `__<6-hex>` of a hash of the raw identity, so a clean name has two `__`
// delimiters and a hashed one three: the two kinds never collide. The name is never parsed back:
// the NameTable keeps wire name → (server, raw tool).

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace lol::tools::mcp {

inline constexpr std::size_t kMaxWireName = 64;
inline constexpr std::size_t kMaxServerSegment = 32;

// The deterministic name for (server, tool), before collision handling.
[[nodiscard]] std::string wire_name(std::string_view server, std::string_view tool);

// The prefix every tool of a server shares (for Registry::remove_prefix).
[[nodiscard]] std::string server_prefix(std::string_view server);

struct ToolRef {
    std::string server;
    std::string tool;

    friend bool operator==(const ToolRef&, const ToolRef&) = default;
};

// Assigns names in call order; a collision gets a deterministic `_2`, `_3`… suffix and never
// overwrites, so the name the model is given always resolves to the tool it was given for.
class NameTable {
public:
    [[nodiscard]] std::string assign(std::string_view server, std::string_view tool);
    [[nodiscard]] std::optional<ToolRef> lookup(std::string_view wire) const;

    void clear() { by_wire_.clear(); }

private:
    std::map<std::string, ToolRef, std::less<>> by_wire_;
};

} // namespace lol::tools::mcp
