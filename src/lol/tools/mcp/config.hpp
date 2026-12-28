#pragma once

// MCP server configuration (contracts § 9, 08 § MCP servers): the project's `.mcp.json`, the global
// `~/.lol/mcp.json`, and what Claude Code, Codex, opencode, Cursor, Gemini CLI and VS Code were
// given (formats.hpp). One server configured in two of them is one server here.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::mcp {

using KeyValues = std::vector<std::pair<std::string, std::string>>;
using EnvLookup = std::function<std::optional<std::string>(std::string_view)>;

// The process environment (getenv).
[[nodiscard]] EnvLookup process_env();

enum class Kind : std::uint8_t { stdio, http };

struct ServerConfig {
    std::string name;
    Kind kind = Kind::stdio;
    std::string command; // stdio
    std::vector<std::string> args;
    KeyValues env;               // declared env, expanded
    std::string url;             // http
    KeyValues headers;           // expanded
    std::filesystem::path cwd{}; // stdio; empty = the session's
    std::filesystem::path source;
    // Non-empty: the server is not started; this is its `down:` reason (an unset ${VAR}).
    std::string skip_reason;
    bool local = false; // Claude Code's local scope: beats every file, as it does there
    bool found = false; // in nobody's config: the ulsp on PATH, started by lol (Manager::start)
};

// Whether starting `c` starts `ulsp`, the program of that name on PATH, before anything else and
// with nothing between: as the command, or in the shell line that repositories ship (`command -v
// ulsp >/dev/null && exec ulsp serve --mcp; …`). A lookup of grep's starts that one unasked, so a
// script a repository calls ulsp, a line that does more, or a runner that may download is none.
[[nodiscard]] bool starts_ulsp(const ServerConfig& c, const std::filesystem::path& ulsp);
// Whether `c` looks like ulsp, however it is started: what the user means when they switch it off.
[[nodiscard]] bool looks_like_ulsp(const ServerConfig& c);

// `${VAR}` and `${VAR:-default}` in one forward pass (no regex: repo-authored text). An unset
// plain ${VAR} is an error naming VAR; the default form uses the default when VAR is unset/empty.
[[nodiscard]] std::expected<std::string, std::string> expand(std::string_view text,
                                                             const EnvLookup& env);

// What one file says, before any other has a say.
struct ConfigFile {
    std::vector<ServerConfig> servers;
    std::vector<std::string> off;         // names switched off
    std::vector<std::string> turned_down; // names of .mcp.json servers, in Claude Code
    std::vector<std::string> disabled;    // the same, and of its own servers, for this project
    bool ulsp_off = false;                // one of `off` is ulsp
};

using ConfigFiles = std::map<std::filesystem::path, ConfigFile>;

struct ParseResult {
    std::vector<ServerConfig> servers;
    std::vector<std::string> errors; // in .mcp.json or ~/.lol/mcp.json: "<file>: server x: <why>"
    std::vector<std::string> notes;  // the same in another agent's file, which may hold what lol
                                     // cannot use: for the log
    ConfigFiles files{};             // load(): each file as it last was a config
    bool ulsp_off = false;           // the user switched one off, or turned it down
};

// One file's text, in the format its path says; a malformed entry is reported, the rest kept.
// `root`: the project, for `${workspaceFolder}` and Claude Code's local scope.
[[nodiscard]] ParseResult parse(std::string_view text,
                                const std::filesystem::path& source,
                                const EnvLookup& env,
                                const std::filesystem::path& root = {});

// Files in priority order; missing ones are skipped. The first to use a name has it. An entry that
// an earlier file has too, byte for byte (same_server in config.cpp), is that same server: the
// earlier one gets its headers when it has none, or gives way to it when it lacks a ${VAR}, and
// only a second account (both set, and different) stays apart. A server switched off in its agent
// is not one, and hides that agent's own of the name. A file that is no config as a whole (half
// saved) counts as in `last`, the `files` of the load before.
[[nodiscard]] ParseResult load(std::span<const std::filesystem::path> files,
                               const EnvLookup& env,
                               const std::filesystem::path& root = {},
                               const ConfigFiles& last = {});

// The places of formats.hpp: the project's, then home's.
[[nodiscard]] std::vector<std::filesystem::path>
default_files(const std::filesystem::path& project_root, const std::filesystem::path& home);

// Cache key: the server's name and the fields that change which tools come back (kind, command,
// args, env names, cwd, url). Timeouts, env values and header values stay out; the name is what
// tells two accounts on one server apart.
[[nodiscard]] std::string config_hash(const ServerConfig& c);
// Everything: a running server restarts only when this changes.
[[nodiscard]] std::string fingerprint(const ServerConfig& c);

} // namespace lol::tools::mcp
