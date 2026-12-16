#pragma once

// MCP server configuration (contracts § 9, 08 § MCP servers): the `mcpServers` format shared with
// Claude Code, read from the project `.mcp.json`, the global `~/.lol/mcp.json` and
// `~/.claude.json`. The other ecosystems' MCP files are imported by the agent's imports table into
// the same shape.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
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
    KeyValues env;     // declared env, expanded
    std::string url;   // http
    KeyValues headers; // expanded
    std::filesystem::path source;
    // Non-empty: the server is not started; this is its `down:` reason (an unset ${VAR}).
    std::string skip_reason;
};

// `${VAR}` and `${VAR:-default}` in one forward pass (no regex: repo-authored text). An unset
// plain ${VAR} is an error naming VAR; the default form uses the default when VAR is unset/empty.
[[nodiscard]] std::expected<std::string, std::string> expand(std::string_view text,
                                                             const EnvLookup& env);

// Parses one file's text. `{"mcpServers": {...}}`; a malformed entry is reported, the rest kept.
struct ParseResult {
    std::vector<ServerConfig> servers;
    std::vector<std::string> errors; // "<file>: server x: <why>"
};

[[nodiscard]] ParseResult
parse(std::string_view json_text, const std::filesystem::path& source, const EnvLookup& env);

// Files in priority order (first wins for a server name); missing files are skipped.
[[nodiscard]] ParseResult load(std::span<const std::filesystem::path> files, const EnvLookup& env);

// project .mcp.json, then ~/.lol/mcp.json, then ~/.claude.json.
[[nodiscard]] std::vector<std::filesystem::path>
default_files(const std::filesystem::path& project_root, const std::filesystem::path& home);

// Cache key: the server's name and the fields that change which tools come back (kind, command,
// args, env names, url). Timeouts, env values and header values stay out; the name is what tells
// two accounts on one server apart.
[[nodiscard]] std::string config_hash(const ServerConfig& c);
// Everything: a running server restarts only when this changes.
[[nodiscard]] std::string fingerprint(const ServerConfig& c);

// Detects edits by (mtime_ns, size, inode) at each changed() call — a turn boundary, no thread.
class ConfigWatch {
public:
    explicit ConfigWatch(std::vector<std::filesystem::path> files);
    // true when any file appeared, vanished or changed since the last call (the first call: true).
    [[nodiscard]] bool changed();

    [[nodiscard]] std::span<const std::filesystem::path> files() const { return files_; }

private:
    struct Stamp {
        bool exists = false;
        std::int64_t mtime_ns = 0;
        std::uintmax_t size = 0;
        std::uint64_t inode = 0;
        friend bool operator==(const Stamp&, const Stamp&) = default;
    };

    std::vector<std::filesystem::path> files_;
    std::vector<Stamp> stamps_;
    bool first_ = true;
};

} // namespace lol::tools::mcp
