#pragma once

// Where each coding agent keeps its MCP servers, and how it writes one down (08 § MCP servers).
// Every format is read into the entry `.mcp.json` would hold, so config.cpp validates one shape.

#include "lol/config/env.hpp"

#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::mcp {

enum class Format : std::uint8_t {
    mcp_servers,  // {"mcpServers": {name: {command, args, env} | {type: "http", url, headers}}}
    claude_state, // the same, plus {"projects": {<root>: {"mcpServers": …}}}: Claude's local scope,
                  // with "disabledMcpServers": [name] beside it
    claude_settings, // no servers, only answers: {"disabledMcpjsonServers": [name]}
    cursor,          // the same, with comments and ${env:X}
    gemini,          // the same, with comments, httpUrl and $X
    vscode,          // {"servers": …}, with comments, ${env:X} and ${input:x}
    opencode, // {"mcp": {name: {type: "local", command: […], environment} | {type: "remote"}}}
    codex,    // TOML: [mcp_servers.name]
};

struct Place {
    std::string_view path; // under the project root, or under home
    Format format;
};

// lol's own file first, then Claude Code's, then the rest: the first to name a server wins.
[[nodiscard]] std::vector<Place> project_places();
[[nodiscard]] std::vector<Place> home_places();

// The format of a file, by where it is; mcp_servers for a path in no table.
[[nodiscard]] Format format_of(const std::filesystem::path& file);

struct Entry {
    std::string name;
    boost::json::value server; // as `.mcp.json` would hold it
    bool off = false;          // switched off in its agent (`enabled: false`, `disabled: true`)
    bool local = false;        // Claude Code's local scope: the user's own for this project
    // No server: the name of one in the project's .mcp.json that the user turned down when Claude
    // Code asked.
    bool turned_down = false;
    // No server: the name of one the user switched off for this project in Claude Code, of the
    // project's or their own.
    bool disabled = false;
};

// The entries of one file. The error starts with a place: `<source>:3:31: not JSON: …`.
[[nodiscard]] std::expected<std::vector<Entry>, std::string>
entries_of(std::string_view text,
           Format format,
           const std::filesystem::path& source,
           const std::filesystem::path& root,
           const config::EnvLookup& env);

} // namespace lol::tools::mcp
