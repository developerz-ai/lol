#pragma once

// Every MCP server of a session (contracts § 9), behind the gateway tools (gateway.hpp). Lazy:
// nothing connects at startup; a server is dialled by the first list or call that needs it (one
// deadline for the whole handshake, single-flight), and its tools/list is kept for the session
// (refreshed on list_changed). Live: reconcile() applies config edits (add / remove /
// restart-if-changed / retry failed), single-flighted. A dead server reconnects lazily, with
// backoff. One Manager per process = one server process per (config, cwd), shared by every
// subagent; it also keeps the session's spilled results (handles).

#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/ids.hpp"
#include "lol/tools/mcp/stdio.hpp"
#include "lol/tools/tool.hpp"
#include "lol/tools/watch.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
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
    std::filesystem::path cwd; // the project: where servers start, and what its configs are for
    // The ulsp on PATH ("" = none), which grep's def and refs dial (code_index.hpp): a server of
    // lol's own when no config starts it and the user switched none off.
    std::filesystem::path ulsp{};
    std::chrono::milliseconds connect_deadline{30'000}; // the whole handshake, per server
    std::chrono::milliseconds call_timeout{300'000};
    // How long a list of every server waits for one, and a list asked for again for its answer.
    std::chrono::milliseconds list_wait{8'000};
    std::chrono::milliseconds shutdown_limit{900}; // for every server together
    std::chrono::milliseconds backoff_min{1'000};  // after a server was connected: 1 s → 10 s
    std::chrono::milliseconds backoff_max{10'000};
    std::chrono::milliseconds cold_backoff{2'000}; // never connected: 2 s · 4^(n-1), 6 tries
    int cold_tries = 6;
    // When a reconnect is due (backoff, give-up); I/O deadlines keep the real clock. Tests fake it.
    // Called under the manager's lock: it must not call back into the manager.
    std::function<Clock::time_point()> now = [] { return Clock::now(); };
    std::size_t result_cap = 50UZ * 1024;
    std::size_t image_cap = 5UZ * 1024 * 1024; // decoded bytes of one picture; apart from the text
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
    // Kills every server, all at once under one kill grace (blocking); no server process outlives
    // the session.
    ~Manager();

    // Desired set of servers; returns at once. start() is the first reconcile.
    void reconcile(std::vector<ServerConfig> servers);

    // With what load() read, so that a file half saved later still counts as it was.
    void start(ParseResult config);

    // Turn boundary: re-stat the config files `watch` looks at; on a change load them and
    // reconcile. A file that no longer parses (saved half way) counts as it last was, and status()
    // says where it breaks. true = reloaded.
    bool reload_if_changed(FileWatch& watch, const EnvLookup& env);

    // News for the agent (contracts § Reminders channel): a server that comes up while no call
    // waits for it (the call that dialled it gave up waiting or was cancelled) is reported here as
    // "mcp server <id> is up: its tools are callable via mcp". Called off the manager's lock.
    void on_up(std::function<void(std::string reminder)> push);

    // One line per server ("github: down: connect timeout"; "ulsp (found on PATH): not connected"
    // for the one lol added), then one per problem in lol's own config files: "config:
    // <file>:<line>:<column>: not JSON: …".
    [[nodiscard]] std::vector<std::string> status() const;

    // The configured servers (id + config label), in id order. Never dials. The ulsp lol found by
    // itself is with them, but alone it is none: the `mcp` tool, whose bytes are paid on every
    // step, is for what the user configured.
    [[nodiscard]] std::vector<ServerRef> servers() const;

    struct Listed {
        std::string id;
        std::string state;          // "ready", "still connecting: …", "not connected", "down: …"
        std::vector<ToolDef> tools; // the live list, or the cached one while still connecting
        std::vector<std::string> dropped{}; // tools the server lists that cannot be offered, why
    };

    // The tools of `ids` (all servers when empty), dialling each that is not connected; every dial
    // starts at once, then each is awaited: the connect deadline bounds it, and list_wait when all
    // are listed. One that is still connecting then says so, and on_up tells when it is up. One
    // named in `ids` that was up already is asked again where a change may have gone unheard.
    [[nodiscard]] boost::asio::awaitable<std::vector<Listed>> list(std::vector<std::string> ids);

    struct Found {
        std::string state;               // as Listed::state
        bool any_tools = false;          // the server's list is not empty
        std::optional<ToolDef> def{};    // the tool asked for, when it is listed
        std::vector<std::string> near{}; // else the listed names a typo away from it
    };

    // One tool of server `id`, dialled first when it is not connected, and asked for its list once
    // more before the tool is said not to be there, where a change of it may have gone unheard.
    [[nodiscard]] boost::asio::awaitable<Found> find(std::string id, std::string tool);

    struct CodeServer {
        std::string id;
        std::vector<ToolDef> tools;
    };

    // The server that is ulsp, for grep's def and refs: one connected that says so, else the first
    // that starts ManagerOptions::ulsp and nothing else, dialled when it is not connected and
    // waited for until `until` (the dial goes on after it, and is no news to the agent). nullopt:
    // there is none, or it is switched off. The error says why it does not answer.
    [[nodiscard]] boost::asio::awaitable<std::expected<std::optional<CodeServer>, std::string>>
    code_server(Clock::time_point until);

    // tools/call on server `id` (connected first when needed). Never retried: a call that may have
    // taken effect is not repeated by lol. The raw result, or why there is none. For
    // Tier::read_only the tool must be marked read-only in the list as it is when the call is sent.
    // Over at `until` when that is before call_timeout's end, the dial included.
    [[nodiscard]] boost::asio::awaitable<std::expected<boost::json::value, std::string>>
    call(std::string id,
         std::string tool,
         boost::json::object args,
         Tier tier = Tier::main,
         Clock::time_point until = Clock::time_point::max());

    // Results kept for the session (handles r1, r2, …): keep() appends one to an unnamed file on
    // `dir`'s disk (one file for all of them, gone with the Manager) and names it. kept_size is
    // nullopt for no such handle; read_kept returns at most `length` bytes from `offset`.
    [[nodiscard]] std::expected<std::string, std::string> keep(const std::filesystem::path& dir,
                                                               std::string_view text);
    [[nodiscard]] std::optional<std::size_t> kept_size(std::string_view handle) const;
    [[nodiscard]] std::expected<std::string, std::string>
    read_kept(std::string_view handle, std::size_t offset, std::size_t length) const;
    [[nodiscard]] std::vector<std::string> handles() const;
    [[nodiscard]] std::size_t result_cap() const;
    [[nodiscard]] std::size_t image_cap() const;
    // No connect, refresh or reconcile in flight (tests and shutdown).
    [[nodiscard]] bool settled() const;

    // Orderly shutdown of every server side by side (close stdin, wait, ladder), over in
    // shutdown_limit.
    [[nodiscard]] boost::asio::awaitable<void> shutdown();

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace lol::tools::mcp
