#include "lol/tools/mcp/manager.hpp"

#include "lol/tools/mcp/http.hpp"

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
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

namespace {

// idle: configured, never dialled (or retired after a config write); dialled on first use.
enum class State : std::uint8_t { idle, connecting, ready, down };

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

    mutable std::mutex mu; // guards everything below; status() and keep() run on other threads
    std::map<std::string, Server, std::less<>> servers; // by config name
    std::vector<std::string> load_errors;
    std::vector<std::string> kept; // handle rN = kept[N-1]
    std::vector<ServerConfig> desired;
    bool reconciling = false;
    bool dirty = false;
    bool stopped = false;
    std::uint64_t next_gen = 0;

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
                }
                self->wake(s);
            }
        }
        if (!keep) {
            co_await client->transport().close();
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
                // The gateway's next mcp_list_tools / mcp_describe_tools sees the new list.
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

    // ---- ids -----------------------------------------------------------------------------------

    // Slugs in config-name order; a slug two names share gets _2, _3… (caller holds mu).
    void assign_ids() {
        std::set<std::string, std::less<>> taken;
        for (auto& [name, s] : servers) {
            auto id = slug(name);
            for (int n = 2; taken.contains(id); ++n) {
                id = std::format("{}_{}", slug(name), n);
            }
            taken.insert(id);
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

    static asio::awaitable<void> reconcile_loop(std::shared_ptr<Impl> self) {
        for (;;) {
            std::vector<ServerConfig> want;
            std::vector<std::shared_ptr<Client>> to_close;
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
                        to_close.push_back(it->second.client);
                    }
                    self->wake(it->second);
                    it = self->servers.erase(it);
                }
                for (auto& c : want) {
                    const auto fp = fingerprint(c);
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
                        if (s.client) {
                            to_close.push_back(s.client);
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
                    }
                }
                self->assign_ids();
            }
            // Old servers close side by side (a slow one doesn't hold up the rest); a replacement
            // dials on its first use, after them.
            if (!to_close.empty()) {
                using Op = decltype(asio::co_spawn(
                    self->strand, to_close.front()->transport().close(), asio::deferred));
                std::vector<Op> ops;
                for (auto& c : to_close) {
                    ops.push_back(
                        asio::co_spawn(self->strand, c->transport().close(), asio::deferred));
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

    // Starts a dial of `s` when it is idle, or down past its backoff (caller holds mu). true when
    // a connect is (now) in flight, so the caller should wait for it.
    bool want_connect(Server& s, Pending& pending) {
        if (s.connecting) {
            return true;
        }
        const bool idle = s.state == State::idle;
        const bool retry = s.state == State::down && Clock::now() >= s.retry_at;
        if (idle || retry || (s.state == State::ready && !s.client)) {
            begin_connect(s, pending); // one attempt, shared by every concurrent caller
            return true;
        }
        return false;
    }

    static std::string state_of(const Server& s) {
        switch (s.state) {
        case State::ready:
            return "ready";
        case State::connecting:
            return "connecting";
        case State::idle:
            return "not connected";
        case State::down:
            break;
        }
        auto out = "down: " + s.reason;
        if (s.retry_at != Clock::time_point::max() && Clock::now() < s.retry_at) {
            const auto left = duration_cast<milliseconds>(s.retry_at - Clock::now());
            out += std::format("; next reconnect in {} ms", left.count());
        }
        return out;
    }

    static asio::awaitable<std::vector<Listed>> do_list(std::shared_ptr<Impl> self,
                                                        std::vector<std::string> ids) {
        std::vector<std::string> names;
        Pending pending;
        {
            const std::scoped_lock lock(self->mu);
            for (auto& [name, s] : self->servers) {
                if (!ids.empty() && !std::ranges::contains(ids, s.id)) {
                    continue;
                }
                names.push_back(name);
                if (!self->stopped) {
                    (void)self->want_connect(s, pending);
                }
            }
        }
        self->spawn(pending);
        std::vector<Listed> out;
        for (const auto& name : names) {
            co_await self->wait_connect(name);
            const std::scoped_lock lock(self->mu);
            if (const auto it = self->servers.find(name); it != self->servers.end()) {
                out.push_back(Listed{
                    .id = it->second.id, .state = state_of(it->second), .tools = it->second.tools});
            }
        }
        std::ranges::sort(out, {}, &Listed::id);
        co_return out;
    }

    static asio::awaitable<std::expected<json::value, std::string>>
    do_call(std::shared_ptr<Impl> self, std::string id, std::string tool, json::object args) {
        std::string name;
        Pending pending;
        bool wait = false;
        {
            const std::scoped_lock lock(self->mu);
            if (self->stopped) {
                co_return std::unexpected(std::string("mcp is shut down"));
            }
            auto* s = self->by_id(id);
            if (s == nullptr) {
                co_return std::unexpected(std::format("mcp server {} is no longer configured", id));
            }
            name = s->config.name;
            wait = self->want_connect(*s, pending);
        }
        self->spawn(pending);
        if (wait) {
            co_await self->wait_connect(name);
        }
        std::shared_ptr<Client> client;
        {
            const std::scoped_lock lock(self->mu);
            const auto it = self->servers.find(name);
            if (it == self->servers.end()) {
                co_return std::unexpected(std::format("mcp server {} is no longer configured", id));
            }
            if (it->second.state != State::ready || !it->second.client) {
                co_return std::unexpected(
                    std::format("mcp server {} is {}", id, state_of(it->second)));
            }
            client = it->second.client;
        }
        // Never retried: a call that may have taken effect is not repeated by lol.
        auto r =
            co_await client->call(tool, std::move(args), Clock::now() + self->options.call_timeout);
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
                s.retry_at = Clock::now();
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

asio::awaitable<std::expected<json::value, std::string>>
Manager::call(std::string id, std::string tool, json::object args) {
    co_return co_await asio::co_spawn(
        impl_->strand,
        Impl::do_call(impl_, std::move(id), std::move(tool), std::move(args)),
        asio::use_awaitable);
}

std::string Manager::keep(std::string text) {
    const std::scoped_lock lock(impl_->mu);
    impl_->kept.push_back(std::move(text));
    return std::format("r{}", impl_->kept.size());
}

std::optional<std::string> Manager::kept(std::string_view handle) const {
    const std::scoped_lock lock(impl_->mu);
    if (handle.size() < 2 || handle.front() != 'r') {
        return std::nullopt;
    }
    std::size_t n = 0;
    for (const char c : handle.substr(1)) {
        if (c < '0' || c > '9' || n > impl_->kept.size()) {
            return std::nullopt;
        }
        n = n * 10 + static_cast<std::size_t>(c - '0');
    }
    if (n == 0 || n > impl_->kept.size()) {
        return std::nullopt;
    }
    return impl_->kept[n - 1];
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

asio::awaitable<void> Manager::shutdown() {
    co_await asio::co_spawn(impl_->strand, Impl::shutdown_all(impl_), asio::use_awaitable);
}

} // namespace lol::tools::mcp
