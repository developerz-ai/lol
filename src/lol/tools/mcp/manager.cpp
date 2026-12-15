#include "lol/tools/mcp/manager.hpp"

#include "lol/tools/executor.hpp"
#include "lol/tools/mcp/http.hpp"
#include "lol/tools/mcp/names.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

namespace {

enum class State : std::uint8_t { connecting, ready, down };

constexpr std::size_t kOneLine = 120;
constexpr std::size_t kSpillPreview = 2UZ * 1024;

bool utf8_continuation(char c) {
    return (static_cast<unsigned char>(c) & 0xC0U) == 0x80U;
}

// At most n bytes from the front, never splitting a UTF-8 sequence.
std::string_view utf8_prefix(std::string_view s, std::size_t n) {
    if (n >= s.size()) {
        return s;
    }
    while (n > 0 && utf8_continuation(s[n])) {
        --n;
    }
    return s.substr(0, n);
}

// At most n bytes from the back, never starting inside a UTF-8 sequence.
std::string_view utf8_suffix(std::string_view s, std::size_t n) {
    if (n >= s.size()) {
        return s;
    }
    auto from = s.size() - n;
    while (from < s.size() && utf8_continuation(s[from])) {
        ++from;
    }
    return s.substr(from);
}

std::string one_line(std::string_view text) {
    auto line = text.substr(0, text.find('\n'));
    if (line.size() > kOneLine) {
        return std::string(utf8_prefix(line, kOneLine)) + "…";
    }
    return std::string(line);
}

} // namespace

struct Manager::Impl : std::enable_shared_from_this<Manager::Impl> {
    struct Server {
        ServerConfig config;
        std::string fp;
        std::string hash;
        State state = State::connecting;
        std::string reason;
        std::shared_ptr<Client> client;
        std::vector<ToolDef> tools;
        bool from_cache = false;
        bool connecting = false;
        bool ever_connected = false;
        int failures = 0;
        Clock::time_point retry_at{};
        std::uint64_t gen = 0;
        std::vector<asio::steady_timer*> waiters; // calls waiting for this connect
        bool refreshing = false;
        bool refresh_pending = false;
    };

    Impl(const asio::any_io_executor& ex, ManagerOptions o, CatalogCache* c, web::Http* h)
        : strand(asio::make_strand(ex)), options(std::move(o)), cache(c), http(h) {}

    asio::strand<asio::any_io_executor> strand;
    ManagerOptions options;
    CatalogCache* cache;
    web::Http* http;

    mutable std::mutex
        mu; // guards servers/names/load_errors for sync() and status() on other threads
    std::map<std::string, Server, std::less<>> servers;
    NameTable names;
    std::map<std::string, ToolRef, std::less<>> deferred_tools;
    std::set<std::string, std::less<>> schema_shown;
    std::vector<std::string> load_errors;
    std::vector<ServerConfig> desired;
    bool reconciling = false;
    bool dirty = false;
    bool stopped = false;
    std::uint64_t next_gen = 0;
    // Clients no longer in `servers` whose close() still runs (a reload retired them, or their
    // handshake failed). Still ours: shutdown waits for them, the destructor kills them.
    std::vector<std::shared_ptr<Client>> closing;
    std::vector<asio::steady_timer*> closing_waiters; // cancelled once `closing` is empty

    // ---- connect -------------------------------------------------------------------------------

    milliseconds backoff(const Server& s) const {
        if (s.ever_connected) {
            auto d = options.backoff_min;
            for (int i = 1; i < s.failures && d < options.backoff_max; ++i) {
                d *= 2;
            }
            return std::min(d, options.backoff_max);
        }
        auto d = options.cold_backoff;
        for (int i = 1; i < s.failures; ++i) {
            d *= 4;
        }
        return d;
    }

    static void wake(Server& s) {
        for (auto* w : s.waiters) {
            w->cancel();
        }
    }

    void mark_down(Server& s, std::string reason) const {
        s.state = State::down;
        s.client.reset();
        ++s.failures;
        s.reason = std::move(reason);
        if (!s.ever_connected && s.failures >= options.cold_tries) {
            s.retry_at = Clock::time_point::max();
            s.reason +=
                std::format(" (gave up after {} tries; edit the config to retry)", s.failures);
        } else {
            s.retry_at = Clock::now() + backoff(s);
        }
    }

    using Pending = std::vector<std::pair<std::string, std::uint64_t>>;

    // A server that never connected and has no cached tools advertises nothing, so no call can
    // retry it: the cold retries (cold_tries, cold_backoff) run on their own timer instead. Caller
    // holds mu, right after mark_down.
    void schedule_cold_retry(const Server& s) {
        if (s.ever_connected || !s.tools.empty() || s.retry_at == Clock::time_point::max()) {
            return;
        }
        // Posted, never spawned here: co_spawn on the strand we run on starts the coroutine
        // inline, and it would take mu, which the caller holds.
        asio::post(strand,
                   [self = shared_from_this(), name = s.config.name, gen = s.gen, at = s.retry_at] {
                       asio::co_spawn(
                           self->strand, cold_retry(self, name, gen, at), asio::detached);
                   });
    }

    static asio::awaitable<void> cold_retry(std::shared_ptr<Impl> self,
                                            std::string name,
                                            std::uint64_t gen,
                                            Clock::time_point at) {
        asio::steady_timer timer(self->strand, at);
        {
            // Registered as a waiter: shutdown, a reload and a connect wake it (cancel the timer).
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (self->stopped || it == self->servers.end() || it->second.gen != gen) {
                co_return;
            }
            it->second.waiters.push_back(&timer);
        }
        (void)co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
        Pending pending;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (it != self->servers.end()) {
                std::erase(it->second.waiters, &timer);
            }
            // Woken early (shut down, replaced, removed, connected, or retried by a call whose
            // failure scheduled its own retry): nothing to do.
            if (self->stopped || it == self->servers.end() || it->second.gen != gen ||
                it->second.state != State::down || it->second.connecting || Clock::now() < at) {
                co_return;
            }
            self->begin_connect(it->second, pending);
        }
        self->spawn(pending);
    }

    // Marks a connect attempt (caller holds mu); spawn() starts it after the lock is released, so
    // the connect coroutine never runs while mu is held.
    void begin_connect(Server& s, Pending& out) {
        s.gen = ++next_gen;
        s.connecting = true;
        // A refresh of the old generation exits on the gen check; its flags must not block the
        // new generation's refreshes.
        s.refreshing = false;
        s.refresh_pending = false;
        if (s.state != State::ready) {
            s.state = State::connecting;
        }
        out.emplace_back(s.config.name, s.gen);
    }

    // Closes a client that is already in `closing`, and takes it out.
    static asio::awaitable<void> close_retired(std::shared_ptr<Impl> self,
                                               std::shared_ptr<Client> client) {
        co_await client->transport().close();
        const std::scoped_lock lock(self->mu);
        std::erase(self->closing, client);
        if (self->closing.empty()) {
            for (auto* w : self->closing_waiters) {
                w->cancel();
            }
        }
    }

    // A server leaving the config, or the old instance of one being replaced: the replacement's
    // connect (at most one entry) waits for this close.
    struct Retired {
        std::string name;
        std::shared_ptr<Client> client;
        Pending successor;
    };

    void spawn(Pending& pending) {
        for (auto& [name, gen] : pending) {
            asio::co_spawn(
                strand, connect(shared_from_this(), std::move(name), gen), asio::detached);
        }
        pending.clear();
    }

    std::expected<std::shared_ptr<Transport>, std::string> open(const ServerConfig& c) const {
        if (c.kind == Kind::http) {
            if (http == nullptr) {
                return std::unexpected(std::string("no HTTP client available"));
            }
            return start_http(*http, c);
        }
        return start_stdio(strand, c, options.cwd, options.stdio);
    }

    static asio::awaitable<void>
    connect(std::shared_ptr<Impl> self, std::string name, std::uint64_t gen) {
        ServerConfig config;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (self->stopped || it == self->servers.end() || it->second.gen != gen) {
                co_return;
            }
            config = it->second.config;
        }
        auto transport = self->open(config);
        if (!transport) {
            const std::scoped_lock lock(self->mu);
            if (auto it = self->servers.find(name);
                it != self->servers.end() && it->second.gen == gen) {
                it->second.connecting = false;
                self->mark_down(it->second, transport.error());
                self->schedule_cold_retry(it->second);
                self->wake(it->second);
            }
            co_return;
        }
        auto client = std::make_shared<Client>(*transport);
        const std::weak_ptr<Impl> weak = self;
        (*transport)
            ->on_notification([weak, name, gen](const std::string& method, const json::value&) {
                if (method != "notifications/tools/list_changed") {
                    return;
                }
                if (auto s = weak.lock()) {
                    s->refresh(name, gen);
                }
            });
        {
            const std::scoped_lock lock(self->mu);
            if (auto it = self->servers.find(name);
                it != self->servers.end() && it->second.gen == gen) {
                it->second.client = client; // so a shutdown during the handshake closes it
            }
        }
        auto hs = co_await client->handshake(Clock::now() + self->options.connect_deadline);
        bool keep = false;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (!self->stopped && it != self->servers.end() && it->second.gen == gen) {
                auto& s = it->second;
                s.connecting = false;
                if (hs) {
                    keep = true;
                    s.state = State::ready;
                    s.reason.clear();
                    s.tools = std::move(hs->tools);
                    s.from_cache = false;
                    s.failures = 0;
                    s.ever_connected = true;
                    if (self->cache != nullptr) {
                        self->cache->put(s.hash, serialize_tools(s.tools));
                    }
                } else {
                    auto& t = client->transport();
                    self->mark_down(s, t.alive() ? describe(hs.error()) : t.diagnostics());
                    self->schedule_cold_retry(s);
                }
                self->wake(s);
            }
            if (!keep) {
                self->closing.push_back(client);
            }
        }
        if (!keep) {
            co_await close_retired(self, client);
        }
    }

    void refresh(const std::string& name, std::uint64_t gen) {
        {
            const std::scoped_lock lock(mu);
            const auto it = servers.find(name);
            if (it == servers.end() || it->second.gen != gen) {
                return;
            }
            if (it->second.refreshing) {
                it->second.refresh_pending = true; // coalesced: the running refresh loops once more
                return;
            }
            it->second.refreshing = true;
        }
        asio::co_spawn(strand, refresh_loop(shared_from_this(), name, gen), asio::detached);
    }

    static asio::awaitable<void>
    refresh_loop(std::shared_ptr<Impl> self, std::string name, std::uint64_t gen) {
        for (;;) {
            std::shared_ptr<Client> client;
            {
                const std::scoped_lock lock(self->mu);
                const auto it = self->servers.find(name);
                if (it == self->servers.end() || it->second.gen != gen || !it->second.client) {
                    if (it != self->servers.end() && it->second.gen == gen) {
                        it->second.refreshing = false; // only the owning generation touches it
                    }
                    co_return;
                }
                it->second.refresh_pending = false;
                client = it->second.client;
            }
            auto listed =
                co_await client->list_tools(Clock::now() + self->options.connect_deadline);
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (it == self->servers.end() || it->second.gen != gen) {
                co_return;
            }
            if (listed) {
                // Applied to the registry at the next sync (turn boundary), never mid-turn.
                it->second.tools = std::move(listed->tools);
                if (self->cache != nullptr) {
                    self->cache->put(it->second.hash, serialize_tools(it->second.tools));
                }
            }
            if (!it->second.refresh_pending) {
                it->second.refreshing = false;
                co_return;
            }
        }
    }

    // ---- reconcile -----------------------------------------------------------------------------

    static asio::awaitable<void> reconcile_loop(std::shared_ptr<Impl> self) {
        for (;;) {
            std::vector<ServerConfig> want;
            std::vector<Retired> to_close;
            Pending pending;
            {
                const std::scoped_lock lock(self->mu);
                if (self->stopped) {
                    self->reconciling = false;
                    co_return;
                }
                self->dirty = false;
                want = self->desired;
                for (auto it = self->servers.begin(); it != self->servers.end();) {
                    const bool kept = std::ranges::any_of(
                        want, [&it](const ServerConfig& c) { return c.name == it->first; });
                    if (kept) {
                        ++it;
                        continue;
                    }
                    if (it->second.client) {
                        to_close.push_back(
                            {.name = it->first, .client = it->second.client, .successor = {}});
                    }
                    self->wake(it->second);
                    it = self->servers.erase(it);
                }
                for (auto& c : want) {
                    const auto fp = fingerprint(c);
                    if (auto it = self->servers.find(c.name); it != self->servers.end()) {
                        auto& s = it->second;
                        if (s.fp == fp) {
                            // Unchanged: a failed server is retried on every config write.
                            if (s.state == State::down && !s.connecting &&
                                s.config.skip_reason.empty()) {
                                s.failures = 0;
                                self->begin_connect(s, pending);
                            }
                            continue;
                        }
                        if (s.client) {
                            to_close.push_back(
                                {.name = c.name, .client = s.client, .successor = {}});
                        }
                        self->wake(s);
                        self->servers.erase(it);
                    }
                    Server s;
                    s.config = c;
                    s.fp = fp;
                    s.hash = config_hash(c);
                    if (self->cache != nullptr) {
                        if (auto cached = self->cache->get(s.hash)) {
                            if (auto tools = deserialize_tools(*cached)) {
                                s.tools = std::move(*tools);
                                s.from_cache = true;
                            }
                        }
                    }
                    auto& placed = self->servers.emplace(c.name, std::move(s)).first->second;
                    if (!placed.config.skip_reason.empty()) {
                        placed.state = State::down;
                        placed.reason = placed.config.skip_reason;
                        placed.retry_at = Clock::time_point::max();
                    } else {
                        self->begin_connect(placed, pending);
                    }
                }
                for (const auto& r : to_close) {
                    self->closing.push_back(r.client);
                }
            }
            // Old servers close side by side. A replacement connects once its own predecessor is
            // gone (it may need the port or lock that one holds); every other server connects now.
            for (auto& r : to_close) {
                if (const auto it = std::ranges::find(pending, r.name, &Pending::value_type::first);
                    it != pending.end()) {
                    r.successor.push_back(std::move(*it));
                    pending.erase(it);
                }
            }
            self->spawn(pending);
            // The next config is read only once these are gone: it may replace or bring back a
            // server whose old process still holds that port or lock.
            if (!to_close.empty()) {
                using Op = decltype(asio::co_spawn(
                    self->strand, close_then_connect(self, Retired{}), asio::deferred));
                std::vector<Op> ops;
                for (auto& r : to_close) {
                    ops.push_back(asio::co_spawn(
                        self->strand, close_then_connect(self, std::move(r)), asio::deferred));
                }
                auto [order, errors] =
                    co_await asio::experimental::make_parallel_group(std::move(ops))
                        .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
                for (const auto& e : errors) {
                    if (e) {
                        std::rethrow_exception(e); // a close never throws; a bug surfaces
                    }
                }
            }
            const std::scoped_lock lock(self->mu);
            if (!self->dirty) {
                self->reconciling = false;
                co_return;
            }
        }
    }

    static asio::awaitable<void> close_then_connect(std::shared_ptr<Impl> self, Retired r) {
        co_await close_retired(self, r.client);
        if (!r.successor.empty() && self->still_wanted(r.successor.front())) {
            self->spawn(r.successor);
        }
    }

    // False when a newer config, not read yet, drops or changes this server: its command must not
    // start any more. The server is then down, not connecting, so that the reload which reads the
    // newest config starts it should that config bring it back.
    bool still_wanted(const Pending::value_type& successor) {
        const std::scoped_lock lock(mu);
        const auto it = servers.find(successor.first);
        if (it == servers.end() || it->second.gen != successor.second) {
            return false;
        }
        auto& s = it->second;
        if (std::ranges::any_of(desired, [&s](const ServerConfig& c) {
                return c.name == s.config.name && fingerprint(c) == s.fp;
            })) {
            return true;
        }
        s.connecting = false;
        s.state = State::down;
        s.reason = "replaced by a newer config";
        s.retry_at = Clock::time_point::max();
        wake(s);
        return false;
    }

    static asio::awaitable<void> shutdown_all(std::shared_ptr<Impl> self) {
        std::vector<std::shared_ptr<Client>> clients;
        {
            const std::scoped_lock lock(self->mu);
            self->stopped = true;
            for (auto& [name, s] : self->servers) {
                if (s.client) {
                    clients.push_back(s.client);
                }
                s.client.reset();
                s.state = State::down;
                s.reason = "shut down";
                self->wake(s);
            }
        }
        for (auto& c : clients) {
            co_await c->transport().close();
        }
        // Retired ones are closing on their own (bounded by the same ladder): wait for the last.
        asio::steady_timer all_closed(self->strand, Clock::time_point::max());
        {
            const std::scoped_lock lock(self->mu);
            if (self->closing.empty()) {
                co_return;
            }
            self->closing_waiters.push_back(&all_closed);
        }
        (void)co_await all_closed.async_wait(asio::as_tuple(asio::use_awaitable));
        const std::scoped_lock lock(self->mu);
        std::erase(self->closing_waiters, &all_closed);
    }

    // ---- calls ---------------------------------------------------------------------------------

    asio::awaitable<void> wait_connect(const std::string& name) {
        asio::steady_timer t(strand, options.connect_deadline);
        {
            const std::scoped_lock lock(mu);
            const auto it = servers.find(name);
            if (it == servers.end() || !it->second.connecting) {
                co_return;
            }
            it->second.waiters.push_back(&t);
        }
        (void)co_await t.async_wait(asio::as_tuple(asio::use_awaitable));
        const std::scoped_lock lock(mu);
        if (auto it = servers.find(name); it != servers.end()) {
            std::erase(it->second.waiters, &t);
        }
    }

    ToolResult bound(ToolResult r,
                     std::size_t serialized,
                     bool read_only,
                     const Ctx& ctx,
                     std::string_view wire) const {
        const auto cap = options.result_cap;
        const auto image_bytes = [&r] { return r.image ? r.image->base64.size() : 0UZ; };
        if (serialized <= cap && r.content.size() + image_bytes() <= cap) {
            return r;
        }
        // One budget for the whole result: text, image and every notice share the cap. An image
        // that does not fit beside the text is dropped (it cannot be cut or read back in parts),
        // and the result says so.
        if (r.image && r.content.size() + image_bytes() > cap) {
            r.content += std::format("\n[image omitted: {} ({} bytes base64): text and image "
                                     "together are over the {}-byte result cap]",
                                     r.image->media_type,
                                     image_bytes(),
                                     cap);
            r.image.reset();
        }
        if (r.content.size() <= cap) {
            return r;
        }
        const auto id = ctx.call_id.empty() ? std::string(wire) : ctx.call_id;
        auto saved = spill_text(ctx.scratch_dir / "mcp", id, r.content);
        const auto hint =
            read_only
                ? std::string("narrow the query to get less")
                : std::string(
                      "this already ran: do NOT call it again to see the rest; read the file");
        const std::string_view all(r.content);
        const auto notice =
            saved ? std::format("\nfull result: {} ({} bytes); read it with read offset=…; {}",
                                saved->string(),
                                all.size(),
                                hint)
                  : std::format("\n[result cut at {} bytes; saving it failed: {}; {}]",
                                cap,
                                saved.error(),
                                hint);
        constexpr std::string_view kGap = "\n…\n";
        // The preview gets what the notice leaves of the cap, split between head and tail.
        const auto room =
            cap > notice.size() + kGap.size() ? cap - notice.size() - kGap.size() : 0UZ;
        const auto half = std::min(kSpillPreview, room / 2);
        const auto head = utf8_prefix(all, half);
        const auto tail =
            all.size() > head.size() + half ? utf8_suffix(all, half) : std::string_view{};
        r.content = std::format("{}{}{}{}", head, kGap, tail, notice);
        return r;
    }

    static asio::awaitable<ToolResult> do_call(std::shared_ptr<Impl> self,
                                               std::string server,
                                               std::string tool,
                                               std::string wire,
                                               std::string fp,
                                               json::object args,
                                               const Ctx& ctx) {
        {
            const std::scoped_lock lock(self->mu);
            if (self->stopped) {
                co_return fail("mcp is shut down");
            }
            // The registry entry was built for one config revision; a same-named replacement may
            // have different tools, so a call through a stale entry is refused, never forwarded.
            if (const auto it = self->servers.find(server);
                it != self->servers.end() && it->second.fp != fp) {
                co_return fail(std::format("mcp server {} was reconfigured; {} is from the old "
                                           "config and is refreshed at the next turn",
                                           server,
                                           wire));
            }
            const auto shown_key = [&]() -> std::string {
                const auto it = self->servers.find(server);
                if (it == self->servers.end()) {
                    return {};
                }
                const auto t = std::ranges::find(it->second.tools, tool, &ToolDef::name);
                return t == it->second.tools.end() ? std::string()
                                                   : wire + '\0' + json::serialize(t->input_schema);
            }();
            if (self->deferred_tools.contains(wire) && !shown_key.empty() &&
                !self->schema_shown.contains(shown_key)) {
                // Many servers: the prompt carries names only; the schema comes on first use.
                const auto it = self->servers.find(server);
                if (it != self->servers.end()) {
                    const auto t = std::ranges::find(it->second.tools, tool, &ToolDef::name);
                    if (t != it->second.tools.end()) {
                        // keyed by the schema too: a list_changed that alters it shows it again
                        self->schema_shown.insert(shown_key);
                        co_return fail(std::format(
                            "first use of {}: its full input schema is below; call it again with "
                            "arguments that match it\n{}",
                            wire,
                            json::serialize(t->input_schema)));
                    }
                }
            }
        }
        bool need_wait = false;
        Pending pending;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(server);
            if (it == self->servers.end()) {
                co_return fail(std::format("mcp server {} is no longer configured", server));
            }
            auto& s = it->second;
            if (s.state != State::ready || !s.client) {
                if (s.connecting) {
                    need_wait = true;
                } else if (s.state == State::down) {
                    if (Clock::now() < s.retry_at) {
                        const auto left = duration_cast<milliseconds>(s.retry_at - Clock::now());
                        co_return fail(std::format(
                            "mcp server {} is down: {}{}",
                            server,
                            s.reason,
                            s.retry_at == Clock::time_point::max()
                                ? std::string()
                                : std::format("; next reconnect in {} ms", left.count())));
                    }
                    self->begin_connect(
                        s, pending); // lazy reconnect: one attempt shared by concurrent calls
                    need_wait = true;
                }
            }
        }
        self->spawn(pending);
        if (need_wait) {
            co_await self->wait_connect(server);
        }
        std::shared_ptr<Client> client;
        bool read_only = false;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(server);
            if (it == self->servers.end()) {
                co_return fail(std::format("mcp server {} is no longer configured", server));
            }
            if (it->second.state != State::ready || !it->second.client) {
                co_return fail(std::format("mcp server {} is down: {}", server, it->second.reason));
            }
            client = it->second.client;
            if (const auto t = std::ranges::find(it->second.tools, tool, &ToolDef::name);
                t != it->second.tools.end()) {
                read_only = t->read_only;
            }
        }
        // Never retried: a call that may have taken effect is not repeated by lol.
        auto r =
            co_await client->call(tool, std::move(args), Clock::now() + self->options.call_timeout);
        if (!r) {
            if (r.error().kind == RpcError::Kind::session_expired) {
                // Not a failure of the server: the next call opens a fresh session at once. This
                // call is not replayed (it may have run).
                const std::scoped_lock lock(self->mu);
                if (auto it = self->servers.find(server);
                    it != self->servers.end() && it->second.client == client) {
                    auto& s = it->second;
                    s.state = State::down;
                    s.client.reset();
                    s.reason = "session expired; a new session opens on the next call";
                    s.retry_at = Clock::now();
                }
            } else if (!client->transport().alive()) {
                const std::scoped_lock lock(self->mu);
                if (auto it = self->servers.find(server);
                    it != self->servers.end() && it->second.client == client) {
                    self->mark_down(it->second, client->transport().diagnostics());
                }
            }
            co_return fail(std::format("{}: {}", wire, describe(r.error())));
        }
        const auto serialized = json::serialize(*r).size();
        co_return self->bound(convert_result(*r), serialized, read_only, ctx, wire);
    }
};

namespace {

// A plain function, not a capturing coroutine lambda: the Tool (and its lambda) may be replaced by
// the next sync while this call is still running.
asio::awaitable<ToolResult> call_tool(std::weak_ptr<Manager::Impl> weak,
                                      std::string server,
                                      std::string raw,
                                      std::string wire,
                                      std::string fp,
                                      const Args& args,
                                      Ctx& ctx) {
    auto self = weak.lock();
    if (!self) {
        co_return fail("mcp is shut down");
    }
    co_return co_await asio::co_spawn(
        self->strand,
        Manager::Impl::do_call(
            self, std::move(server), std::move(raw), std::move(wire), std::move(fp), args, ctx),
        asio::use_awaitable);
}

} // namespace

Manager::Manager(const asio::any_io_executor& executor,
                 ManagerOptions options,
                 CatalogCache* cache,
                 web::Http* http)
    : impl_(std::make_shared<Impl>(executor, std::move(options), cache, http)) {
}

Manager::~Manager() {
    std::vector<std::shared_ptr<Client>> clients;
    {
        const std::scoped_lock lock(impl_->mu);
        impl_->stopped = true;
        clients = impl_->closing;
        for (auto& [name, s] : impl_->servers) {
            if (s.client) {
                clients.push_back(s.client);
            }
            s.client.reset();
            impl_->wake(s);
        }
    }
    for (auto& c : clients) {
        c->transport().kill_now();
    }
}

void Manager::reconcile(std::vector<ServerConfig> servers) {
    {
        const std::scoped_lock lock(impl_->mu);
        impl_->desired = std::move(servers);
        if (impl_->reconciling) {
            impl_->dirty = true; // the running reconcile loops once more with the latest set
            return;
        }
        impl_->reconciling = true;
    }
    asio::co_spawn(impl_->strand, Impl::reconcile_loop(impl_), asio::detached);
}

bool Manager::reload_if_changed(ConfigWatch& watch, const EnvLookup& env) {
    if (!watch.changed()) {
        return false;
    }
    auto loaded = load(watch.files(), env);
    {
        const std::scoped_lock lock(impl_->mu);
        impl_->load_errors = std::move(loaded.errors);
    }
    reconcile(std::move(loaded.servers));
    return true;
}

void Manager::sync(Registry& registry) {
    const std::scoped_lock lock(impl_->mu);
    registry.remove_prefix("mcp__");
    // Wire names are kept for the whole session: a retired name stays reserved, so a stale call
    // can never reach a tool that later took the same name.
    impl_->deferred_tools.clear();
    std::size_t total = 0;
    for (const auto& [name, s] : impl_->servers) {
        total += s.tools.size();
    }
    const bool defer = total > impl_->options.defer_threshold;
    const std::weak_ptr<Impl> weak = impl_;
    for (const auto& [server, s] : impl_->servers) {
        for (const auto& t : s.tools) {
            const auto wire = impl_->names.assign(server, t.name);
            Tool tool;
            tool.name = wire;
            tool.description = defer ? one_line(t.description) : t.description;
            tool.schema = defer ? json::object{{"type", "object"}} : t.input_schema;
            tool.run = [weak, srv = server, raw = t.name, wire, fp = s.fp](const Args& args,
                                                                           Ctx& ctx) {
                return call_tool(weak, srv, raw, wire, fp, args, ctx);
            };
            if (defer) {
                impl_->deferred_tools.emplace(wire, ToolRef{.server = server, .tool = t.name});
            }
            if (auto added = registry.add(std::move(tool)); !added) {
                impl_->load_errors.push_back(added.error());
            }
        }
    }
}

std::vector<std::string> Manager::status() const {
    const std::scoped_lock lock(impl_->mu);
    std::vector<std::string> out;
    for (const auto& [name, s] : impl_->servers) {
        switch (s.state) {
        case State::ready:
            out.push_back(std::format("{}: {} tools", name, s.tools.size()));
            break;
        case State::connecting:
            out.push_back(
                s.from_cache ? std::format("{}: connecting ({} cached tools)", name, s.tools.size())
                             : std::format("{}: connecting", name));
            break;
        case State::down:
            out.push_back(std::format("{}: down: {}", name, s.reason));
            break;
        }
    }
    for (const auto& e : impl_->load_errors) {
        out.push_back(std::format("config: {}", e));
    }
    return out;
}

std::optional<json::object> Manager::full_schema(std::string_view wire_name) const {
    const std::scoped_lock lock(impl_->mu);
    const auto ref = impl_->names.lookup(wire_name);
    if (!ref) {
        return std::nullopt;
    }
    const auto it = impl_->servers.find(ref->server);
    if (it == impl_->servers.end()) {
        return std::nullopt;
    }
    const auto t = std::ranges::find(it->second.tools, ref->tool, &ToolDef::name);
    if (t == it->second.tools.end()) {
        return std::nullopt;
    }
    return t->input_schema;
}

bool Manager::deferred() const {
    const std::scoped_lock lock(impl_->mu);
    return !impl_->deferred_tools.empty();
}

bool Manager::settled() const {
    const std::scoped_lock lock(impl_->mu);
    if (impl_->reconciling) {
        return false;
    }
    return std::ranges::none_of(impl_->servers, [](const auto& kv) {
        return kv.second.connecting || kv.second.refreshing;
    });
}

asio::awaitable<void> Manager::shutdown() {
    co_await asio::co_spawn(impl_->strand, Impl::shutdown_all(impl_), asio::use_awaitable);
}

} // namespace lol::tools::mcp
