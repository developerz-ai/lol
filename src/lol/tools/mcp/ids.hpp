#pragma once

// One id spelling for MCP servers and tools (contracts § 9): server ids are slugs [a-z0-9_] that
// list output and call input share verbatim; tool names are the server's own, bare. Resolution
// refuses rather than guesses, and every refusal says how to repair the call.

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::mcp {

// Lowercased; every character outside [a-z0-9_] becomes '_' (so `-` is `_`); "server" when empty.
[[nodiscard]] std::string slug(std::string_view name);

struct ServerRef {
    std::string id;    // the slug (unique in the session)
    std::string label; // the config name as written
};

// Exact id, then the label (as written, then in any case: another server may have its slug), then
// the slug of `input`, then a unique subset of tokens. Ambiguous or unknown → an error naming the
// candidates.
[[nodiscard]] std::expected<std::string, std::string>
resolve_server(std::string_view input, std::span<const ServerRef> servers);

// Why a `tool` argument the server does not list is wrong: a placeholder, or one of lol's own
// tools. The error says what to do instead. Asked only after the lookup misses, since a server may
// really offer a tool named `read` (and `server.tool` is legal in MCP: split_hint).
[[nodiscard]] std::expected<void, std::string> check_tool_name(std::string_view tool);

// For a tool name that was not found: when it looks like `<server>.<tool>` or `<server>__<tool>`,
// the hint to split it; else empty.
[[nodiscard]] std::string split_hint(std::string_view tool);

// Up to 3 of `names` a typo away from `want` (edit distance, case ignored, at most a third of its
// length and at least 2), closest first: the "did you mean" of an unknown tool.
[[nodiscard]] std::vector<std::string> near_names(std::string_view want,
                                                  std::span<const std::string_view> names);

// A `server` argument that is a placeholder rather than an id.
[[nodiscard]] std::expected<void, std::string> check_server_name(std::string_view server);

} // namespace lol::tools::mcp
