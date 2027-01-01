#include "lol/tools/mcp/manager.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/mcp/http.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

namespace {

// idle: configured, never dialled (or retired after a config write); dialled on first use.
enum class State : std::uint8_t { idle, connecting, ready, down };

constexpr std::chrono::milliseconds kRefreshGap{1000}; // list_changed: one tools/list a second

constexpr std::string_view kUlsp = "ulsp"; // the program, and what it calls itself

} // namespace

struct Manager::Impl : std::enable_shared_from_this<Manager::Impl> {
    struct Server {
        ServerConfig config;
        std::string id; // the slug the gateway shows and takes
        std::string fp;
        std::string hash;
        State state = State::idle;
        std::string reason;
        std::shared_ptr<Client> client;
        std::vector<ToolDef> tools;
        std::vector<std::string> dropped;
        bool from_cache = false;
        bool connecting = false;
        bool ever_connected = false;
        int failures = 0;
        Clock::time_point retry_at{};
        // When the last list_changed refresh started: the next waits out kRefreshGap from it.
        Clock::time_point last_refresh{};
        std::uint64_t gen = 0;
        std::uint64_t entry = 0; // this entry's identity: a reload's replacement gets a new one
        std::vector<asio::steady_timer*> waiters; // calls waiting for this connect
        // Set when this entry replaced a running server: expires once that one has closed. The
        // dial waits for it, since both may need the same port or lock file.
        std::shared_ptr<asio::steady_timer> predecessor_closed;
        bool refreshing = false;
        bool refresh_pending = false;
        int watchers = 0;     // calls that will read this server's state once its dial ends
        bool awaited = false; // the agent asked for it since the last dial ended
        std::string says;     // the name it gave itself at the last handshake
    };

    // A call that reads a server's state after its dial: while one does, the server coming up is
    // that call's answer, not news. Released when the call has read it, or when it is cancelled.
    class Watch {
    public:
        Watch(Impl& impl, Server& s) : impl_(&impl), name_(s.config.name), entry_(s.entry) {
            ++s.watchers;
            s.awaited = true;
        }

        Watch(const Watch&) = delete;
        Watch& operator=(const Watch&) = delete;

        Watch(Watch&& o) noexcept
            : impl_(std::exchange(o.impl_, nullptr)), name_(std::move(o.name_)), entry_(o.entry_) {}

        Watch& operator=(Watch&&) = delete;

        ~Watch() {
            if (impl_ != nullptr) {
                const std::scoped_lock lock(impl_->mu);
                release_locked();
            }
        }

        // The caller holds mu.
        void release_locked() {
            if (impl_ == nullptr) {
                return;
            }
            // Only the entry this watch counted on: a reload's replacement under the same name
            // keeps its own count, which a stale release must never touch.
            if (const auto it = impl_->servers.find(name_); it != impl_->servers.end() &&
                                                            it->second.entry == entry_ &&
                                                            it->second.watchers > 0) {
                auto& s = it->second;
                --s.watchers;
                s.awaited = s.awaited && s.connecting; // else its state was the answer
            }
            impl_ = nullptr;
        }

    private:
        Impl* impl_;
        std::string name_;
        std::uint64_t entry_;
    };

    Impl(const asio::any_io_executor& ex, ManagerOptions o, CatalogCache* c, web::Http* h)
        : strand(asio::make_strand(ex)), options(std::move(o)), cache(c), http(h) {}

    asio::strand<asio::any_io_executor> strand;
    ManagerOptions options;
    CatalogCache* cache;
    web::Http* http;

    mutable std::mutex mu; // guards everything below; status() and keep() run on other threads
    std::map<std::string, Server, std::less<>> servers; // by config name
    std::vector<std::string> load_errors;
    // Every id handed out this session, by config name: an id never moves to another server.
    std::map<std::string, std::string, std::less<>> ids;

    struct Kept {
        std::size_t offset = 0; // in spool
        std::size_t size = 0;
    };

    UniqueFd spool; // opened by the first keep(), then open until the end: one fd for all results
    std::size_t spool_end = 0;

    std::vector<Kept> kept;                               // handle rN = kept[N-1]
    const Kept* find_kept(std::string_view handle) const; // caller holds mu
    std::vector<ServerConfig> desired;
    ConfigFiles files; // the config files as each last was one

    struct Closing {
        std::shared_ptr<Client> client;
        std::shared_ptr<asio::steady_timer> closed; // expires once the client has closed
    };

    // Clients no server entry holds any more (replaced, removed, a failed handshake), until they
    // have closed: shutdown waits for them and the destructor kills them.
    std::vector<Closing> retiring;
    std::function<void(std::string)> on_up; // under mu; called without it
    bool reconciling = false;
    bool dirty = false;
    bool stopped = false;
    std::uint64_t next_gen = 0;
    std::uint64_t next_entry = 0;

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
            s.retry_at = options.now() + backoff(s);
        }
    }

    using Pending = std::vector<std::pair<std::string, std::uint64_t>>;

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
        std::shared_ptr<asio::steady_timer> gate;
        {
            const std::scoped_lock lock(self->mu);
            if (const auto it = self->servers.find(name); it != self->servers.end()) {
                gate = it->second.predecessor_closed;
            }
        }
        if (gate) {
            (void)co_await gate->async_wait(asio::as_tuple(asio::use_awaitable));
        }
        ServerConfig config;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (self->stopped || it == self->servers.end() || it->second.gen != gen) {
                co_return;
            }
            auto& s = it->second;
            // While it waited, a newer config the reload has not read yet may have dropped or
            // changed it: then its command must not start. Idle, so it dials again on use should
            // that config bring it back.
            if (std::ranges::none_of(self->desired, [&s](const ServerConfig& c) {
                    return c.name == s.config.name && fingerprint(c) == s.fp;
                })) {
                s.connecting = false;
                s.state = State::idle;
                self->wake(s);
                co_return;
            }
            config = s.config;
        }
        auto transport = self->open(config);
        if (!transport) {
            const std::scoped_lock lock(self->mu);
            if (auto it = self->servers.find(name);
                it != self->servers.end() && it->second.gen == gen) {
                it->second.connecting = false;
                self->mark_down(it->second, transport.error());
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
        Closing failed;
        std::function<void(std::string)> tell;
        std::string news;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (!self->stopped && it != self->servers.end() && it->second.gen == gen) {
                auto& s = it->second;
                s.connecting = false;
                const bool awaited = std::exchange(s.awaited, false);
                if (hs) {
                    keep = true;
                    s.says = std::move(hs->server_name);
                    s.state = State::ready;
                    s.reason.clear();
                    s.tools = std::move(hs->tools);
                    s.dropped = std::move(hs->dropped);
                    s.from_cache = false;
                    s.failures = 0;
                    s.ever_connected = true;
                    if (self->cache != nullptr) {
                        self->cache->put(s.hash, serialize_tools(s.tools));
                    }
                    if (s.watchers == 0 && awaited && self->on_up) {
                        tell = self->on_up;
                        news = std::format("mcp server {} is up: its tools are callable via mcp",
                                           s.id);
                    }
                } else {
                    auto& t = client->transport();
                    self->mark_down(s, t.alive() ? describe(hs.error()) : t.diagnostics());
                }
                self->wake(s);
            }
            if (!keep) {
                failed = self->retire(client);
                if (it != self->servers.end() && it->second.gen == gen) {
                    it->second.predecessor_closed = failed.closed; // a retry waits for it
                }
            }
        }
        if (tell) {
            tell(std::move(news));
        }
        if (!keep) {
            co_await close_old(self, std::move(failed));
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

    // A server that announces a change on every list would keep this busy: at most one list a
    // second, counted from the last one's start whether or not a refresh ran in between, and the
    // announcements in the gap coalesced into it.
    static asio::awaitable<void>
    refresh_loop(std::shared_ptr<Impl> self, std::string name, std::uint64_t gen) {
        for (;;) {
            std::shared_ptr<Client> client;
            auto not_before = Clock::time_point::min();
            {
                const std::scoped_lock lock(self->mu);
                const auto it = self->servers.find(name);
                if (it == self->servers.end() || it->second.gen != gen || !it->second.client) {
                    if (it != self->servers.end() && it->second.gen == gen) {
                        it->second.refreshing = false; // only the owning generation touches it
                    }
                    co_return;
                }
                const auto now = Clock::now();
                if (now < it->second.last_refresh + kRefreshGap) {
                    not_before = it->second.last_refresh + kRefreshGap;
                } else {
                    it->second.refresh_pending = false;
                    it->second.last_refresh = now;
                    client = it->second.client;
                }
            }
            if (!client) {
                asio::steady_timer gap(self->strand, not_before);
                (void)co_await gap.async_wait(asio::as_tuple(asio::use_awaitable));
                continue; // the server is looked up again: it may have gone meanwhile
            }
            auto listed =
                co_await client->list_tools(Clock::now() + self->options.connect_deadline);
            {
                const std::scoped_lock lock(self->mu);
                const auto it = self->servers.find(name);
                if (it == self->servers.end() || it->second.gen != gen) {
                    co_return;
                }
                if (listed) {
                    self->take_list(it->second, std::move(*listed));
                }
                if (!it->second.refresh_pending) {
                    it->second.refreshing = false;
                    co_return;
                }
            }
        }
    }

    // The gateway's next list or describe sees the new list (caller holds mu).
    void take_list(Server& s, Handshake listed) const {
        s.tools = std::move(listed.tools);
        s.dropped = std::move(listed.dropped);
        if (cache != nullptr) {
            cache->put(s.hash, serialize_tools(s.tools));
        }
    }

    // All of `work` at once, until the last of it is done.
    static asio::awaitable<void> side_by_side(asio::strand<asio::any_io_executor> on,
                                              std::vector<asio::awaitable<void>> work) {
        if (work.empty()) {
            co_return;
        }
        using Op = decltype(asio::co_spawn(on, std::move(work.front()), asio::deferred));
        std::vector<Op> ops;
        ops.reserve(work.size());
        for (auto& each : work) {
            ops.push_back(asio::co_spawn(on, std::move(each), asio::deferred));
        }
        auto awaited = co_await asio::experimental::make_parallel_group(std::move(ops))
                           .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
        auto& [order, errors] = awaited;
        for (const auto& e : errors) {
            if (e) {
                std::rethrow_exception(e); // cancelled, or a bug
            }
        }
    }

    // Asks a server that is up for its list again where a change of it may have gone unheard
    // (Transport::hears_changes); the last list stays when it does not answer by then.
    static asio::awaitable<void>
    list_anew(std::shared_ptr<Impl> self, std::string name, Clock::time_point by) {
        std::shared_ptr<Client> client;
        std::uint64_t gen = 0;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (it == self->servers.end() || it->second.state != State::ready ||
                !it->second.client || it->second.client->transport().hears_changes()) {
                co_return;
            }
            client = it->second.client;
            gen = it->second.gen;
        }
        auto listed = co_await client->list_tools(by);
        const std::scoped_lock lock(self->mu);
        const auto it = self->servers.find(name);
        if (listed && it != self->servers.end() && it->second.gen == gen) {
            self->take_list(it->second, std::move(*listed));
        }
    }

    // ---- ids -----------------------------------------------------------------------------------

    // Slugs in config-name order; a slug two names share gets _2, _3… (caller holds mu). A name
    // keeps its id for the session, and a removed server's id is not given to another.
    void assign_ids() {
        std::set<std::string, std::less<>> taken;
        for (const auto& [name, id] : ids) {
            taken.insert(id);
        }
        for (auto& [name, s] : servers) {
            if (const auto known = ids.find(name); known != ids.end()) {
                s.id = known->second;
                continue;
            }
            auto id = slug(name);
            for (int n = 2; taken.contains(id); ++n) {
                id = std::format("{}_{}", slug(name), n);
            }
            taken.insert(id);
            ids.emplace(name, id);
            s.id = std::move(id);
        }
    }

    Server* by_id(std::string_view id) {
        for (auto& [name, s] : servers) {
            if (s.id == id) {
                return &s;
            }
        }
        return nullptr;
    }

    // ---- reconcile -----------------------------------------------------------------------------

    // Puts a client on the retiring list (caller holds mu); close_old() must follow.
    Closing retire(std::shared_ptr<Client> client) {
        return retiring.emplace_back(Closing{.client = std::move(client),
                                             .closed = std::make_shared<asio::steady_timer>(
                                                 strand, asio::steady_timer::time_point::max())});
    }

    static asio::awaitable<void> close_client(std::shared_ptr<Client> client,
                                              Clock::time_point by) {
        co_await client->transport().close(by);
    }

    static asio::awaitable<void> close_old(std::shared_ptr<Impl> self, Closing c) {
        co_await c.client->transport().close();
        // Wakes whoever waits: the dial that replaces it, a shutdown.
        c.closed->expires_at(asio::steady_timer::time_point::min());
        const std::scoped_lock lock(self->mu);
        std::erase_if(self->retiring, [&c](const Closing& r) { return r.closed == c.closed; });
    }

    static asio::awaitable<void> reconcile_loop(std::shared_ptr<Impl> self) {
        for (;;) {
            std::vector<ServerConfig> want;
            std::vector<Closing> to_close;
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
                        to_close.push_back(self->retire(it->second.client));
                    }
                    self->wake(it->second);
                    it = self->servers.erase(it);
                }
                for (auto& c : want) {
                    const auto fp = fingerprint(c);
                    std::shared_ptr<asio::steady_timer> gate;
                    if (auto it = self->servers.find(c.name); it != self->servers.end()) {
                        auto& s = it->second;
                        if (s.fp == fp) {
                            // Unchanged: a failed server is retried, on next use, after every
                            // config write.
                            if (s.state == State::down && !s.connecting &&
                                s.config.skip_reason.empty()) {
                                s.failures = 0;
                                s.state = State::idle;
                                s.reason.clear();
                            }
                            continue;
                        }
                        gate = s.predecessor_closed; // never dialled: its wait is still ours
                        if (s.client) {
                            to_close.push_back(self->retire(s.client));
                            gate = to_close.back().closed;
                        }
                        self->wake(s);
                        self->servers.erase(it);
                    }
                    Server s;
                    s.entry = ++self->next_entry;
                    s.config = c;
                    s.fp = fp;
                    s.hash = config_hash(c);
                    s.predecessor_closed = std::move(gate);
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
                    }
                }
                self->assign_ids();
            }
            // Old servers close side by side: a slow one holds up only the dial that replaces it.
            std::vector<asio::awaitable<void>> closing;
            for (auto& c : to_close) {
                closing.push_back(close_old(self, std::move(c)));
            }
            co_await side_by_side(self->strand, std::move(closing));
            const std::scoped_lock lock(self->mu);
            if (!self->dirty) {
                self->reconciling = false;
                co_return;
            }
        }
    }

    static asio::awaitable<void> shutdown_all(std::shared_ptr<Impl> self) {
        const auto by = Clock::now() + self->options.shutdown_limit;
        std::vector<std::shared_ptr<Client>> clients;
        std::vector<Closing> retiring;
        {
            const std::scoped_lock lock(self->mu);
            self->stopped = true;
            retiring = self->retiring;
            for (const auto& c : retiring) {
                clients.push_back(c.client); // closing already: hurried along
            }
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
        // All at once: each may take its exit window and kill grace, and they do not wait on each
        // other.
        if (!clients.empty()) {
            using Op = decltype(asio::co_spawn(
                self->strand, close_client(std::shared_ptr<Client>{}, by), asio::deferred));
            std::vector<Op> ops;
            ops.reserve(clients.size());
            for (auto& c : clients) {
                ops.push_back(asio::co_spawn(self->strand, close_client(c, by), asio::deferred));
            }
            (void)co_await asio::experimental::make_parallel_group(std::move(ops))
                .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
        }
        // One a reload caught in its own kill grace does not hold the rest up.
        asio::steady_timer limit(self->strand, by);
        limit.async_wait([retiring, by](const boost::system::error_code& ec) {
            if (!ec) {
                for (const auto& c : retiring) {
                    c.client->transport().kill_now(by);
                }
            }
        });
        for (auto& c : retiring) { // being closed already
            (void)co_await c.closed->async_wait(asio::as_tuple(asio::use_awaitable));
        }
    }

    // ---- calls ---------------------------------------------------------------------------------

    asio::awaitable<void> wait_connect(const std::string& name) {
        return wait_connect(name, Clock::now() + options.connect_deadline);
    }

    asio::awaitable<void> wait_connect(const std::string& name, Clock::time_point until) {
        asio::steady_timer t(strand, until);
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

    // Starts a dial of `s` when it is idle, or down past its backoff (caller holds mu). true when
    // a connect is (now) in flight, so the caller should wait for it.
    bool want_connect(Server& s, Pending& pending) {
        if (s.connecting) {
            return true;
        }
        const bool idle = s.state == State::idle;
        const bool retry = s.state == State::down && options.now() >= s.retry_at;
        if (idle || retry || (s.state == State::ready && !s.client)) {
            begin_connect(s, pending); // one attempt, shared by every concurrent caller
            return true;
        }
        return false;
    }

    std::string state_of(const Server& s) const {
        switch (s.state) {
        case State::ready:
            return "ready";
        case State::connecting:
            return "still connecting: a reminder tells when it is up";
        case State::idle:
            return "not connected";
        case State::down:
            break;
        }
        auto out = "down: " + s.reason;
        if (const auto now = options.now();
            s.retry_at != Clock::time_point::max() && now < s.retry_at) {
            const auto left = duration_cast<milliseconds>(s.retry_at - now);
            out += std::format("; next reconnect in {} ms", left.count());
        }
        return out;
    }

    static asio::awaitable<std::vector<Listed>> do_list(std::shared_ptr<Impl> self,
                                                        std::vector<std::string> ids) {
        std::vector<std::string> names;
        std::vector<Watch> watches;
        std::vector<asio::awaitable<void>> again; // of those the call named, if listed before it
        Pending pending;
        const auto until = Clock::now() + (ids.empty() ? std::min(self->options.list_wait,
                                                                  self->options.connect_deadline)
                                                       : self->options.connect_deadline);
        const auto by = std::min(until, Clock::now() + self->options.list_wait);
        {
            const std::scoped_lock lock(self->mu);
            for (auto& [name, s] : self->servers) {
                if (!ids.empty() && !std::ranges::contains(ids, s.id)) {
                    continue;
                }
                names.push_back(name);
                watches.emplace_back(*self, s);
                if (!self->stopped && !self->want_connect(s, pending) && !ids.empty()) {
                    again.push_back(list_anew(self, name, by));
                }
            }
        }
        self->spawn(pending);
        co_await side_by_side(self->strand, std::move(again));
        std::vector<Listed> out;
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto& name = names[i];
            co_await self->wait_connect(name, until);
            const std::scoped_lock lock(self->mu);
            watches[i].release_locked();
            if (const auto it = self->servers.find(name); it != self->servers.end()) {
                out.push_back(Listed{.id = it->second.id,
                                     .state = self->state_of(it->second),
                                     .tools = it->second.tools,
                                     .dropped = it->second.dropped});
            }
        }
        std::ranges::sort(out, {}, &Listed::id);
        co_return out;
    }

    static asio::awaitable<Found>
    do_find(std::shared_ptr<Impl> self, std::string id, std::string tool) {
        std::string name;
        std::optional<Watch> watch;
        Pending pending;
        bool known = false; // listed before this call
        {
            const std::scoped_lock lock(self->mu);
            if (auto* s = self->by_id(id); s != nullptr) {
                name = s->config.name;
                watch.emplace(*self, *s);
                known = !self->stopped && !self->want_connect(*s, pending);
            }
        }
        self->spawn(pending);
        co_await self->wait_connect(name);
        auto found = self->look_up(name, tool, watch);
        if (!found.def && known) {
            co_await list_anew(self, name, Clock::now() + self->options.list_wait);
            found = self->look_up(name, tool, watch);
        }
        co_return found;
    }

    // `tool` in the list as it is now; the watch has read the server's state and is let go.
    Found look_up(const std::string& name, const std::string& tool, std::optional<Watch>& watch) {
        const std::scoped_lock lock(mu);
        if (watch) {
            watch->release_locked();
        }
        const auto it = servers.find(name);
        if (it == servers.end()) {
            return Found{.state = "no longer configured"};
        }
        const auto& tools = it->second.tools;
        Found out{.state = state_of(it->second), .any_tools = !tools.empty()};
        if (const auto t = std::ranges::find(tools, tool, &ToolDef::name); t != tools.end()) {
            out.def = *t;
        } else {
            std::vector<std::string_view> names;
            names.reserve(tools.size());
            for (const auto& def : tools) {
                names.emplace_back(def.name);
            }
            out.near = near_names(tool, names);
        }
        return out;
    }

    // The server code_server() asks (caller holds mu). One that is up and says another name, or
    // none, is not it, whatever its command.
    Server* ulsp_locked() {
        for (auto& [name, s] : servers) {
            if (s.state == State::ready && s.says == kUlsp) {
                return &s;
            }
        }
        for (auto& [name, s] : servers) {
            if (s.state != State::ready && s.config.skip_reason.empty() &&
                (s.says.empty() || s.says == kUlsp) && starts_ulsp(s.config, options.ulsp)) {
                return &s;
            }
        }
        return nullptr;
    }

    static asio::awaitable<std::expected<std::optional<CodeServer>, std::string>>
    do_code_server(std::shared_ptr<Impl> self, Clock::time_point until) {
        std::string name;
        Pending pending;
        {
            const std::scoped_lock lock(self->mu);
            auto* s = self->stopped ? nullptr : self->ulsp_locked();
            if (s == nullptr) {
                co_return std::nullopt;
            }
            name = s->config.name;
            (void)self->want_connect(*s, pending);
        }
        self->spawn(pending);
        co_await self->wait_connect(name, until);
        const std::scoped_lock lock(self->mu);
        // Chosen anew: the handshake may have given another name, and the config may be another.
        const auto* s = self->stopped ? nullptr : self->ulsp_locked();
        if (s == nullptr) {
            co_return std::nullopt;
        }
        if (s->state == State::connecting) {
            co_return std::unexpected(std::string("still starting"));
        }
        if (s->state != State::ready) {
            co_return std::unexpected(self->state_of(*s));
        }
        co_return CodeServer{.id = s->id, .tools = s->tools};
    }

    static asio::awaitable<std::expected<json::value, std::string>>
    do_call(std::shared_ptr<Impl> self,
            std::string id,
            std::string tool,
            json::object args,
            Tier tier,
            Clock::time_point until) {
        std::string name;
        std::shared_ptr<Client> client;
        // A server that died while idle is dialled again before anything is sent: nothing of this
        // call reached it, so a fresh connection is safe. Once only.
        for (int attempt = 0; !client; ++attempt) {
            std::optional<Watch> watch;
            Pending pending;
            bool wait = false;
            {
                const std::scoped_lock lock(self->mu);
                if (self->stopped) {
                    co_return std::unexpected(std::string("mcp is shut down"));
                }
                auto* s = self->by_id(id);
                if (s == nullptr) {
                    co_return std::unexpected(
                        std::format("mcp server {} is no longer configured", id));
                }
                name = s->config.name;
                watch.emplace(*self, *s);
                wait = self->want_connect(*s, pending);
            }
            self->spawn(pending);
            if (wait) {
                co_await self->wait_connect(
                    name, std::min(until, Clock::now() + self->options.connect_deadline));
            }
            const std::scoped_lock lock(self->mu);
            watch->release_locked();
            const auto it = self->servers.find(name);
            if (it == self->servers.end()) {
                co_return std::unexpected(std::format("mcp server {} is no longer configured", id));
            }
            auto& s = it->second;
            if (s.state != State::ready || !s.client) {
                co_return std::unexpected(
                    std::format("mcp server {} is {}", id, self->state_of(s)));
            }
            if (tier == Tier::read_only && std::ranges::none_of(s.tools, [&tool](const ToolDef& t) {
                    return t.name == tool && t.read_only;
                })) {
                co_return std::unexpected(
                    std::format("not sent: `{}` is no longer marked read-only", tool));
            }
            if (s.client->transport().alive() || attempt > 0) {
                client = s.client;
            } else {
                s.state = State::idle; // dialled at once by the next round, no backoff
                s.client.reset();
            }
        }
        // Never retried: a call that may have taken effect is not repeated by lol.
        auto r = co_await client->call(
            tool, std::move(args), std::min(until, Clock::now() + self->options.call_timeout));
        if (r) {
            co_return std::move(*r);
        }
        if (r.error().kind == RpcError::Kind::session_expired) {
            // Not a failure of the server: the next call opens a fresh session at once. This call
            // is not replayed (it may have run).
            const std::scoped_lock lock(self->mu);
            if (auto it = self->servers.find(name);
                it != self->servers.end() && it->second.client == client) {
                auto& s = it->second;
                s.state = State::down;
                s.client.reset();
                s.reason = "session expired; a new session opens on the next call";
                s.retry_at = self->options.now();
            }
        } else if (!client->transport().alive()) {
            const std::scoped_lock lock(self->mu);
            if (auto it = self->servers.find(name);
                it != self->servers.end() && it->second.client == client) {
                self->mark_down(it->second, client->transport().diagnostics());
            }
        }
        co_return std::unexpected(describe(r.error()));
    }
};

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
        for (auto& [name, s] : impl_->servers) {
            if (s.client) {
                clients.push_back(s.client);
            }
            s.client.reset();
            impl_->wake(s);
        }
        for (const auto& c : impl_->retiring) {
            clients.push_back(c.client);
        }
    }
    // Side by side: each may take its whole grace.
    const auto by = Clock::now() + impl_->options.stdio.kill_grace;
    for (const auto& c : clients) {
        c->transport().ask_to_stop();
    }
    for (const auto& c : clients) {
        c->transport().kill_now(by);
    }
}

void Manager::on_up(std::function<void(std::string reminder)> push) {
    const std::scoped_lock lock(impl_->mu);
    impl_->on_up = std::move(push);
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

void Manager::start(ParseResult config) {
    const auto is_one = [this](const ServerConfig& c) {
        return c.name == kUlsp || starts_ulsp(c, impl_->options.ulsp);
    };
    if (!impl_->options.ulsp.empty() && !config.ulsp_off &&
        std::ranges::none_of(config.servers, is_one)) {
        config.servers.push_back(ServerConfig{.name = std::string(kUlsp),
                                              .command = impl_->options.ulsp.string(),
                                              .args = {"serve", "--mcp"},
                                              .env = {},
                                              .url = {},
                                              .headers = {},
                                              .source = {},
                                              .skip_reason = {},
                                              .found = true});
    }
    {
        const std::scoped_lock lock(impl_->mu);
        impl_->load_errors = std::move(config.errors);
        impl_->files = std::move(config.files);
    }
    reconcile(std::move(config.servers));
}

bool Manager::reload_if_changed(FileWatch& watch, const EnvLookup& env) {
    if (watch.changed().empty()) {
        return false;
    }
    std::vector<std::filesystem::path> files;
    for (const auto& w : watch.paths()) {
        files.push_back(w.path);
    }
    ConfigFiles last;
    {
        const std::scoped_lock lock(impl_->mu);
        last = impl_->files;
    }
    start(load(files, env, impl_->options.cwd, last));
    return true;
}

std::vector<std::string> Manager::status() const {
    const std::scoped_lock lock(impl_->mu);
    std::vector<std::string> out;
    for (const auto& [config_name, s] : impl_->servers) {
        const auto name = config_name + (s.config.found ? " (found on PATH)" : "");
        switch (s.state) {
        case State::ready:
            out.push_back(std::format("{}: {} tools", name, s.tools.size()));
            break;
        case State::connecting:
            out.push_back(
                s.from_cache ? std::format("{}: connecting ({} cached tools)", name, s.tools.size())
                             : std::format("{}: connecting", name));
            break;
        case State::idle:
            out.push_back(
                s.from_cache
                    ? std::format("{}: not connected ({} cached tools)", name, s.tools.size())
                    : std::format("{}: not connected", name));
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

bool Manager::settled() const {
    const std::scoped_lock lock(impl_->mu);
    if (impl_->reconciling) {
        return false;
    }
    return std::ranges::none_of(impl_->servers, [](const auto& kv) {
        return kv.second.connecting || kv.second.refreshing;
    });
}

std::vector<ServerRef> Manager::servers() const {
    const std::scoped_lock lock(impl_->mu);
    std::vector<ServerRef> out;
    if (std::ranges::all_of(impl_->servers,
                            [](const auto& kv) { return kv.second.config.found; })) {
        return out;
    }
    for (const auto& [name, s] : impl_->servers) {
        out.push_back(ServerRef{.id = s.id, .label = name});
    }
    std::ranges::sort(out, {}, &ServerRef::id);
    return out;
}

asio::awaitable<std::vector<Manager::Listed>> Manager::list(std::vector<std::string> ids) {
    co_return co_await asio::co_spawn(
        impl_->strand, Impl::do_list(impl_, std::move(ids)), asio::use_awaitable);
}

asio::awaitable<Manager::Found> Manager::find(std::string id, std::string tool) {
    co_return co_await asio::co_spawn(
        impl_->strand, Impl::do_find(impl_, std::move(id), std::move(tool)), asio::use_awaitable);
}

asio::awaitable<std::expected<std::optional<Manager::CodeServer>, std::string>>
Manager::code_server(Clock::time_point until) {
    co_return co_await asio::co_spawn(
        impl_->strand, Impl::do_code_server(impl_, until), asio::use_awaitable);
}

asio::awaitable<std::expected<json::value, std::string>> Manager::call(
    std::string id, std::string tool, json::object args, Tier tier, Clock::time_point until) {
    co_return co_await asio::co_spawn(
        impl_->strand,
        Impl::do_call(impl_, std::move(id), std::move(tool), std::move(args), tier, until),
        asio::use_awaitable);
}

std::expected<std::string, std::string> Manager::keep(const std::filesystem::path& dir,
                                                      std::string_view text) {
    const auto failed = [&dir](int err) {
        return std::unexpected(
            std::format("{}: {}", dir.string(), std::generic_category().message(err)));
    };
    Impl::Kept entry{.offset = 0, .size = text.size()};
    int fd = -1;
    {
        const std::scoped_lock lock(impl_->mu);
        if (!impl_->spool) {
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (ec) {
                return failed(ec.value());
            }
            auto name = (dir / "mcp-XXXXXX").string();
            UniqueFd file(::mkostemp(name.data(), O_CLOEXEC));
            // Unlinked at once: the descriptor alone holds it, so there is nothing to clean up.
            if (!file || ::unlink(name.c_str()) != 0) {
                return failed(errno);
            }
            impl_->spool = std::move(file);
        }
        fd = impl_->spool.get();
        entry.offset = impl_->spool_end; // this range is ours: the write needs no lock
        impl_->spool_end += text.size();
    }
    auto at = entry.offset;
    while (!text.empty()) {
        const auto n = ::pwrite(fd, text.data(), text.size(), static_cast<off_t>(at));
        if (n < 0 && errno != EINTR) {
            const int err = errno;
            // Give back what was written (a full disk), unless a later result already follows it.
            const std::scoped_lock lock(impl_->mu);
            if (impl_->spool_end == entry.offset + entry.size &&
                ::ftruncate(fd, static_cast<off_t>(entry.offset)) == 0) {
                impl_->spool_end = entry.offset;
            }
            return failed(err);
        }
        const auto wrote = n < 0 ? 0 : static_cast<std::size_t>(n);
        at += wrote;
        text.remove_prefix(wrote);
    }
    const std::scoped_lock lock(impl_->mu);
    impl_->kept.push_back(entry);
    return std::format("r{}", impl_->kept.size());
}

const Manager::Impl::Kept* Manager::Impl::find_kept(std::string_view handle) const {
    if (!handle.starts_with('r')) {
        return nullptr;
    }
    std::size_t n = 0;
    const auto* end = handle.data() + handle.size();
    const auto parsed = std::from_chars(handle.data() + 1, end, n);
    if (parsed.ec != std::errc{} || parsed.ptr != end || n == 0 || n > kept.size()) {
        return nullptr;
    }
    return &kept[n - 1];
}

std::optional<std::size_t> Manager::kept_size(std::string_view handle) const {
    const std::scoped_lock lock(impl_->mu);
    const auto* k = impl_->find_kept(handle);
    return k == nullptr ? std::nullopt : std::optional(k->size);
}

std::expected<std::string, std::string>
Manager::read_kept(std::string_view handle, std::size_t offset, std::size_t length) const {
    Impl::Kept k;
    int fd = -1;
    {
        const std::scoped_lock lock(impl_->mu);
        const auto* found = impl_->find_kept(handle);
        if (found == nullptr) {
            return std::unexpected(std::format("no handle `{}`", handle));
        }
        k = *found; // never rewritten, so the read needs no lock
        fd = impl_->spool.get();
    }
    offset = std::min(offset, k.size);
    std::string out(std::min(length, k.size - offset), '\0');
    std::size_t got = 0;
    while (got < out.size()) {
        const auto n = ::pread(
            fd, out.data() + got, out.size() - got, static_cast<off_t>(k.offset + offset + got));
        if (n == 0 || (n < 0 && errno != EINTR)) {
            return std::unexpected(std::format(
                "{}: {}", handle, n == 0 ? "cut short" : std::generic_category().message(errno)));
        }
        got += n < 0 ? 0 : static_cast<std::size_t>(n);
    }
    return out;
}

std::vector<std::string> Manager::handles() const {
    const std::scoped_lock lock(impl_->mu);
    std::vector<std::string> out;
    for (std::size_t i = 1; i <= impl_->kept.size(); ++i) {
        out.push_back(std::format("r{}", i));
    }
    return out;
}

std::size_t Manager::result_cap() const {
    return impl_->options.result_cap;
}

std::size_t Manager::image_cap() const {
    return impl_->options.image_cap;
}

asio::awaitable<void> Manager::shutdown() {
    co_await asio::co_spawn(impl_->strand, Impl::shutdown_all(impl_), asio::use_awaitable);
}

} // namespace lol::tools::mcp
