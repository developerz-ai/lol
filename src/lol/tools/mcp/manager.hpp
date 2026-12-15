#pragma once

// Every MCP server of a session (contracts § 9). Never blocks the prompt: servers connect in the
// background, in parallel, one deadline each; the last good tools/list from the CatalogCache is
// used at once. Live: reconcile() applies config edits (add / remove / restart-if-changed / retry
// failed), single-flighted. A dead server reconnects lazily, with backoff, when a call needs it.
// One Manager per process = one server process per (config, cwd), shared by every subagent.

#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/stdio.hpp"
#include "lol/tools/tool.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::web {
class Http;
} // namespace lol::tools::web

namespace lol::tools::mcp {

// The last good tools/list per server, keyed by config_hash (store backs it with lol.db).
class CatalogCache {
public:
    CatalogCache() = default;
    CatalogCache(const CatalogCache&) = delete;
    CatalogCache& operator=(const CatalogCache&) = delete;
    CatalogCache(CatalogCache&&) = delete;
    CatalogCache& operator=(CatalogCache&&) = delete;
    virtual ~CatalogCache() = default;

    [[nodiscard]] virtual std::optional<std::string> get(std::string_view config_hash) = 0;
    virtual void put(std::string_view config_hash, std::string_view tools_json) = 0;
};

struct ManagerOptions {
    std::filesystem::path cwd;
    std::chrono::milliseconds connect_deadline{30'000}; // the whole handshake, per server
    std::chrono::milliseconds call_timeout{300'000};
    std::chrono::milliseconds backoff_min{1'000}; // after a server was connected: 1 s → 10 s
    std::chrono::milliseconds backoff_max{10'000};
    std::chrono::milliseconds cold_backoff{2'000}; // never connected: 2 s · 4^(n-1), 6 tries
    int cold_tries = 6;
    std::size_t defer_threshold = 25; // more MCP tools than this → names + one line, schema on use
    std::size_t result_cap = 50UZ * 1024;
    StdioOptions stdio;
};

class Manager {
public:
    // cache and http may be null (no cache; http servers then report down).
    Manager(const boost::asio::any_io_executor& executor,
            ManagerOptions options,
            CatalogCache* cache,
            web::Http* http);
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;
    Manager(Manager&&) = delete;
    Manager& operator=(Manager&&) = delete;
    // Kills every server (blocking ladder); no server process outlives the session.
    ~Manager();

    // Desired set of servers; returns at once. start() is the first reconcile.
    void reconcile(std::vector<ServerConfig> servers);

    void start(std::vector<ServerConfig> servers) { reconcile(std::move(servers)); }

    // Turn boundary: re-stat the config files; on a change load them and reconcile. true =
    // reloaded.
    bool reload_if_changed(ConfigWatch& watch, const EnvLookup& env);

    // Applies the current catalog to the registry (all mcp__* tools replaced, deterministic order).
    // Call at a turn boundary only: tool definitions are part of the cached prompt prefix.
    void sync(Registry& registry);
    // One line per server, for the prompt and the banner: "github: down: connect timeout".
    [[nodiscard]] std::vector<std::string> status() const;
    // The full schema of a deferred tool (sent the first time it is used).
    [[nodiscard]] std::optional<boost::json::object> full_schema(std::string_view wire_name) const;
    [[nodiscard]] bool deferred() const;
    // No connect, refresh or reconcile in flight (tests and shutdown).
    [[nodiscard]] bool settled() const;

    // Orderly shutdown of every server (close stdin, wait, ladder).
    [[nodiscard]] boost::asio::awaitable<void> shutdown();

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace lol::tools::mcp
