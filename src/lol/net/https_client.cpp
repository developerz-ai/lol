#include "lol/net/https_client.hpp"

#include "lol/net/ca.hpp"
#include "lol/net/dial.hpp"
#include "lol/net/url.hpp"
#include "lol/version.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <sys/socket.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/execution/context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/query.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/stream_traits.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/buffer_body.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <ranges>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace lol::net {

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
using asio::ip::tcp;
using Clock = std::chrono::steady_clock;
using TlsStream = ssl::stream<beast::tcp_stream>;

constexpr auto kTuple = asio::as_tuple(asio::use_awaitable);
constexpr std::size_t kReadBuffer = std::size_t{64} << 10U;
constexpr std::size_t kHeaderLimit = std::size_t{64} << 10U;
constexpr std::size_t kHeadRead = std::size_t{4} << 10U; // one raw read while awaiting the head
constexpr std::size_t kErrorBodyLimit = std::size_t{1} << 20U;
constexpr int kKeepAliveIdleSeconds = 30;
constexpr std::size_t kMaxIdleTotal = 64;      // idle sockets across every origin
constexpr std::size_t kMaxCachedSessions = 64; // TLS sessions, one per host
constexpr std::size_t kMaxDnsEntries = 256;
constexpr std::size_t kMaxLookups = 32; // lookup threads alive in the process
constexpr unsigned kMaxInterim = 8;     // 1xx heads before the final one

constexpr std::array<std::string_view, 5> kCrossOriginSafe = {
    "accept", "accept-language", "cache-control", "content-type", "user-agent"};

struct SessionFree {
    void operator()(SSL_SESSION* session) const noexcept { SSL_SESSION_free(session); }
};

using SessionPtr = std::unique_ptr<SSL_SESSION, SessionFree>;

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

http::verb to_verb(Method method) {
    switch (method) {
    case Method::get:
        return http::verb::get;
    case Method::head:
        return http::verb::head;
    case Method::post:
        return http::verb::post;
    case Method::put:
        return http::verb::put;
    case Method::patch:
        return http::verb::patch;
    case Method::delete_:
        return http::verb::delete_;
    }
    return http::verb::get;
}

std::string base64(std::string_view in) {
    std::string out((4 * ((in.size() + 2) / 3)) + 1, '\0');
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                  reinterpret_cast<const unsigned char*>(in.data()),
                                  static_cast<int>(in.size()));
    out.resize(static_cast<std::size_t>(n));
    return out;
}

// A request target without its query, for messages: a query may carry an API key.
std::string_view without_query(std::string_view target) {
    return target.substr(0, target.find('?'));
}

// Host header: the port only when it isn't the scheme's default.
std::string host_header(const Url& url) {
    const std::string authority = url.authority();
    const bool default_port = url.port == (url.tls ? 443 : 80);
    return default_port ? authority.substr(0, authority.rfind(':')) : authority;
}

bool is_closed(const boost::system::error_code& ec) {
    return ec == http::error::end_of_stream || ec == http::error::partial_message ||
           ec == asio::error::eof || ec == asio::error::connection_reset ||
           ec == asio::error::broken_pipe || ec == ssl::error::stream_truncated;
}

Error to_error(const boost::system::error_code& ec, std::string_view what, Code fallback) {
    if (ec == beast::error::timeout) {
        return make_error(Code::timeout, std::format("{}: timed out", what));
    }
    if (ec == asio::error::operation_aborted) {
        return make_error(Code::cancelled, std::format("{}: cancelled", what));
    }
    if (is_closed(ec)) {
        return make_error(Code::closed,
                          std::format("{}: connection closed by peer ({})", what, ec.message()));
    }
    if (ec == http::error::body_limit || ec == http::error::header_limit) {
        return make_error(Code::too_large, std::format("{}: {}", what, ec.message()));
    }
    if (&ec.category() == &http::make_error_code(http::error::bad_version).category()) {
        return make_error(Code::protocol,
                          std::format("{}: malformed HTTP ({})", what, ec.message()));
    }
    return make_error(fallback, std::format("{}: {}", what, ec.message()));
}

// True when an idle pooled socket is still usable: no EOF and no unexpected bytes. A connection
// that was opened and never used (a pre-warm) may hold the TLS 1.3 session tickets the server
// sent after the handshake, which look like any other record from outside OpenSSL: bytes are
// expected there, and the next request's read takes them in.
bool idle_socket_alive(tcp::socket& socket, bool unused_tls) {
    char byte = 0;
    const auto n = ::recv(socket.native_handle(), &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n == 1) {
        return unused_tls;
    }
    return n < 0 && errno == EAGAIN; // EWOULDBLOCK is the same value on Linux
}

void tune_socket(tcp::socket& socket) {
    boost::system::error_code ec; // tuning is best effort: a socket without it still works
    socket.set_option(tcp::no_delay(true), ec);
    socket.set_option(asio::socket_base::keep_alive(true), ec);
    const int idle = kKeepAliveIdleSeconds;
    (void)::setsockopt(socket.native_handle(), IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
}

} // namespace

// ---- connection ---------------------------------------------------------------

namespace detail {

struct Connection {
    // Plain TCP, or TLS over it (heap-held: an SSL stream is not cheaply movable).
    using Transport = std::variant<beast::tcp_stream, std::unique_ptr<TlsStream>>;

    Connection(std::string pool_key,
               std::string tls_host,
               asio::execution_context* context,
               Transport t)
        : key(std::move(pool_key))
        , owner(context)
        , host(std::move(tls_host))
        , transport(std::move(t)) {}

    std::string key;
    asio::execution_context* owner; // the io_context whose services run this socket
    std::string host;               // for the TLS session cache
    Transport transport;
    beast::flat_buffer buffer;
    std::unique_ptr<std::array<char, kReadBuffer>> body; // allocated on first body read
    Clock::time_point idle_since;
    Clock::time_point deadline = Clock::time_point::max();
    // An operation ended past its deadline. Beast's timeout handler for it may still be queued on
    // that request's strand and reads the stream's state when it runs: on a pooled connection, the
    // next request's strand writes that state. Never pooled.
    bool late = false;
    bool unused = false; // warmed, no request sent on it yet

    void expires_after(std::chrono::milliseconds timeout) {
        deadline = Clock::now() + timeout; // not after Beast's own
        tcp().expires_after(timeout);
    }

    // After every operation expires_after() covered.
    void finished() { late = late || Clock::now() >= deadline; }

    // One call site for both stream types: f(stream) must return the same type.
    template <class F>
    decltype(auto) with_stream(F&& f) {
        return std::visit(
            [&f](auto& t) -> decltype(auto) {
                if constexpr (std::is_same_v<std::decay_t<decltype(t)>, beast::tcp_stream>) {
                    return std::forward<F>(f)(t);
                } else {
                    return std::forward<F>(f)(*t);
                }
            },
            transport);
    }

    beast::tcp_stream& tcp() {
        return with_stream(
            [](auto& stream) -> beast::tcp_stream& { return beast::get_lowest_layer(stream); });
    }

    [[nodiscard]] TlsStream* tls() noexcept {
        auto* held = std::get_if<std::unique_ptr<TlsStream>>(&transport);
        return held != nullptr ? held->get() : nullptr;
    }

    void close() {
        boost::system::error_code ignored; // the socket is being thrown away
        tcp().socket().close(ignored);
    }
};

} // namespace detail

using detail::Connection;

// ---- client --------------------------------------------------------------------

namespace detail {

using Endpoints = std::vector<tcp::endpoint>;

// One name lookup per host:port at a time: callers arriving while it runs wait for its answer
// instead of starting another, so a stalled DNS server never piles up resolver work. Callers
// poll for the answer: the lookup's thread never touches a caller's io_context.
struct Lookup {
    std::mutex mutex;
    std::optional<std::expected<Endpoints, std::string>> result;
};

// The DNS cache and the running lookups. Shared with the lookup threads, which outlive the
// client when getaddrinfo stalls: nothing here refers back to the client.
struct DnsState {
    struct Entry {
        Endpoints endpoints;
        Clock::time_point expires;
    };

    std::mutex mutex; // guards both maps
    std::unordered_map<std::string, Entry> cache;
    std::unordered_map<std::string, std::shared_ptr<Lookup>> running;

    // Under `mutex`.
    std::optional<Endpoints> cached(const std::string& key) const {
        if (auto it = cache.find(key); it != cache.end() && it->second.expires > Clock::now()) {
            return it->second.endpoints;
        }
        return std::nullopt;
    }

    // Under `mutex`.
    void store(const std::string& key, Endpoints endpoints, std::chrono::milliseconds ttl) {
        if (cache.size() >= kMaxDnsEntries) {
            const auto now = Clock::now();
            std::erase_if(cache, [&](const auto& entry) { return entry.second.expires <= now; });
            if (cache.size() >= kMaxDnsEntries) {
                cache.erase(cache.begin());
            }
        }
        cache.insert_or_assign(
            key, Entry{.endpoints = std::move(endpoints), .expires = Clock::now() + ttl});
    }
};

// Shared by the client and every open Stream (which returns its connection here).
struct ClientCore : std::enable_shared_from_this<ClientCore> {
    explicit ClientCore(ClientOptions opts) : options(std::move(opts)) {
        if (options.user_agent.empty()) {
            options.user_agent = std::format("lol/{}", kVersion);
        }
    }

    ~ClientCore() {
        for (auto& [key, idle] : pool) {
            for (auto& conn : idle) {
                conn->close();
            }
        }
    }

    ClientCore(const ClientCore&) = delete;
    ClientCore& operator=(const ClientCore&) = delete;
    ClientCore(ClientCore&&) = delete;
    ClientCore& operator=(ClientCore&&) = delete;

    ClientOptions options;

    std::atomic<std::uint64_t> dns_lookups{0};
    std::atomic<std::uint64_t> dns_hits{0};
    std::atomic<std::uint64_t> connects{0};
    std::atomic<std::uint64_t> reused{0};
    std::atomic<std::uint64_t> tls_handshakes{0};
    std::atomic<std::uint64_t> tls_resumed{0};

    std::mutex mutex; // guards everything below
    std::unordered_map<std::string, std::deque<std::unique_ptr<Connection>>> pool;

    std::map<std::string, SessionPtr, std::less<>> sessions;
    std::optional<std::expected<ssl::context, Error>> tls_context; // built on first https use
    std::unordered_set<const asio::execution_context*> watched;    // contexts with a PoolService
    std::shared_ptr<DnsState> dns = std::make_shared<DnsState>();

    std::expected<ssl::context*, Error> context();
    std::unique_ptr<Connection> take_idle(const std::string& key);
    void release(std::unique_ptr<Connection> conn);
    void collect_stale(Clock::time_point now, std::vector<std::unique_ptr<Connection>>& out);
    void discard(std::vector<std::unique_ptr<Connection>>& conns);
    void remember_session(Connection& conn);
    void forget_context(const asio::execution_context* context);

    asio::awaitable<std::expected<std::vector<tcp::endpoint>, Error>>
    resolve(const std::string& host, std::uint16_t port);
    asio::awaitable<std::expected<std::unique_ptr<Connection>, Error>>
    connect(const Url& url,
            const std::optional<Url>& proxy,
            std::string key,
            asio::execution_context* owner);
    asio::awaitable<std::expected<void, Error>>
    tunnel(beast::tcp_stream& stream, const Url& url, const Url& proxy) const;
    asio::awaitable<std::expected<std::unique_ptr<TlsStream>, Error>>
    handshake(beast::tcp_stream stream, const Url& url);
    asio::awaitable<std::expected<Stream, Error>>
    open_once(std::shared_ptr<ClientCore> self, const Url& url, const Request& request);
};

} // namespace detail

using detail::ClientCore;

namespace {

std::expected<ssl::context, Error> make_tls_context(const std::string& ca_file) {
    ssl::context ctx(ssl::context::tls_client);
    SSL_CTX* native = ctx.native_handle();
    SSL_CTX_set_min_proto_version(native, TLS1_2_VERSION);
    SSL_CTX_set_session_cache_mode(native,
                                   SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL_STORE);
    static constexpr std::array<unsigned char, 9> kAlpn = {
        8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    SSL_CTX_set_alpn_protos(native, kAlpn.data(), kAlpn.size());
    ctx.set_verify_mode(ssl::verify_peer);

    boost::system::error_code ec;
    const auto source = find_ca_bundle(ca_file, std::getenv, path_exists);
    if (!source) {
        ctx.set_default_verify_paths(ec);
    } else if (source->kind == CaSource::Kind::file) {
        ctx.load_verify_file(source->path, ec);
    } else {
        for (const auto part : std::views::split(std::string_view(source->path), ':')) {
            if (ctx.add_verify_path(std::string(part.begin(), part.end()), ec); ec) {
                break;
            }
        }
    }
    if (ec) {
        return std::unexpected(make_error(Code::tls,
                                          std::format("cannot load CA certificates from '{}': {}",
                                                      source ? source->path : "OpenSSL defaults",
                                                      ec.message()),
                                          "set SSL_CERT_FILE to a PEM CA bundle"));
    }
    return ctx;
}

std::string
pool_key(const Url& url, const std::optional<Url>& proxy, const asio::execution_context* owner) {
    return std::format(
        "{}|{}|{}", url.origin(), proxy ? proxy->authority() : "", static_cast<const void*>(owner));
}

} // namespace

std::expected<ssl::context*, Error> ClientCore::context() {
    const std::scoped_lock lock(mutex);
    if (!tls_context) {
        tls_context.emplace(make_tls_context(options.ca_file));
    }
    if (!*tls_context) {
        return std::unexpected(tls_context->error());
    }
    return &**tls_context;
}

// Under `mutex`: moves out every expired idle connection, of any origin, then the oldest
// ones beyond kMaxIdleTotal, so origins visited once don't keep their sockets forever.
void ClientCore::collect_stale(Clock::time_point now,
                               std::vector<std::unique_ptr<Connection>>& out) {
    std::size_t total = 0;
    for (auto it = pool.begin(); it != pool.end();) {
        auto& idle = it->second; // oldest first
        while (!idle.empty() && now - idle.front()->idle_since >= options.pool_idle_timeout) {
            out.push_back(std::move(idle.front()));
            idle.pop_front();
        }
        total += idle.size();
        it = idle.empty() ? pool.erase(it) : std::next(it);
    }
    for (; total > kMaxIdleTotal; --total) {
        const auto oldest = std::ranges::min_element(
            pool, {}, [](const auto& entry) { return entry.second.front()->idle_since; });
        out.push_back(std::move(oldest->second.front()));
        oldest->second.pop_front();
        if (oldest->second.empty()) {
            pool.erase(oldest);
        }
    }
}

// Outside `mutex`: keeps their TLS sessions and closes them.
void ClientCore::discard(std::vector<std::unique_ptr<Connection>>& conns) {
    for (auto& conn : conns) {
        remember_session(*conn);
        conn->close();
    }
    conns.clear();
}

std::unique_ptr<Connection> ClientCore::take_idle(const std::string& key) {
    std::vector<std::unique_ptr<Connection>> stale;
    for (;;) {
        std::unique_ptr<Connection> conn;
        {
            const std::scoped_lock lock(mutex);
            collect_stale(Clock::now(), stale);
            const auto it = pool.find(key);
            if (it != pool.end()) {
                conn = std::move(it->second.back()); // most recently used first
                it->second.pop_back();
                if (it->second.empty()) {
                    pool.erase(it);
                }
            }
        }
        discard(stale);
        // The liveness probe is a syscall: made outside the lock.
        if (!conn ||
            idle_socket_alive(conn->tcp().socket(), conn->unused && conn->tls() != nullptr)) {
            return conn;
        }
        stale.push_back(std::move(conn));
        discard(stale);
    }
}

void ClientCore::remember_session(Connection& conn) {
    TlsStream* tls = conn.tls();
    if (tls == nullptr) {
        return;
    }
    // A copy, not SSL_get1_session's shared reference: freeing an SSL without SSL_shutdown
    // (every close here) marks its own session not resumable, which would kill the cached one.
    SSL_SESSION* live = SSL_get0_session(tls->native_handle());
    if (live == nullptr || SSL_SESSION_is_resumable(live) == 0) {
        return;
    }
    SessionPtr session(SSL_SESSION_dup(live));
    if (!session) {
        return; // out of memory: the next connect does a full handshake
    }
    const std::scoped_lock lock(mutex);
    if (sessions.size() >= kMaxCachedSessions && !sessions.contains(conn.host)) {
        sessions.erase(sessions.begin()); // bounded: a full handshake is the only cost
    }
    sessions.insert_or_assign(conn.host, std::move(session));
}

// Lives in each io_context that has pooled sockets. Its shutdown runs before the services
// those sockets use are destroyed, and closes them, so a client may outlive the io_context.
class PoolService : public asio::execution_context::service {
public:
    static inline asio::execution_context::id id; // the key asio::use_service looks up

    explicit PoolService(asio::execution_context& owner) : service(owner) {}

    void watch(std::weak_ptr<ClientCore> core) {
        const std::scoped_lock lock(mutex_);
        std::erase_if(clients_, [](const auto& weak) { return weak.expired(); });
        clients_.push_back(std::move(core));
    }

private:
    void shutdown() override {
        std::vector<std::weak_ptr<ClientCore>> watching;
        {
            const std::scoped_lock lock(mutex_);
            watching.swap(clients_);
        }
        for (const auto& weak : watching) {
            if (const auto core = weak.lock()) {
                core->forget_context(&context());
            }
        }
    }

    std::mutex mutex_;
    std::vector<std::weak_ptr<ClientCore>> clients_;
};

void ClientCore::forget_context(const asio::execution_context* context) {
    std::vector<std::unique_ptr<Connection>> dropped;
    {
        const std::scoped_lock lock(mutex);
        watched.erase(context);
        for (auto it = pool.begin(); it != pool.end();) {
            auto& idle = it->second;
            for (auto conn = idle.begin(); conn != idle.end();) {
                if ((*conn)->owner == context) {
                    dropped.push_back(std::move(*conn));
                    conn = idle.erase(conn);
                } else {
                    ++conn;
                }
            }
            it = idle.empty() ? pool.erase(it) : std::next(it);
        }
    }
    for (auto& conn : dropped) {
        conn->close();
    }
}

void ClientCore::release(std::unique_ptr<Connection> conn) {
    remember_session(*conn);
    conn->idle_since = Clock::now();
    bool first_in_context = false;
    {
        const std::scoped_lock lock(mutex);
        first_in_context = watched.insert(conn->owner).second;
    }
    if (first_in_context) {
        asio::use_service<PoolService>(*conn->owner).watch(weak_from_this());
    }
    std::vector<std::unique_ptr<Connection>> stale;
    {
        const std::scoped_lock lock(mutex);
        auto& idle = pool[conn->key];
        idle.push_back(std::move(conn));
        if (idle.size() > options.max_idle_per_host) {
            stale.push_back(std::move(idle.front()));
            idle.pop_front();
        }
        collect_stale(Clock::now(), stale);
    }
    discard(stale);
}

namespace {

using detail::Endpoints;
using detail::Lookup;

// Lookup threads alive in this process, whichever client started them. A thread holds its
// permit until its blocking lookup returns, so clients replaced after a stalled lookup can't
// pile up threads stuck in getaddrinfo.
std::atomic<std::size_t>& lookup_threads() {
    static std::atomic<std::size_t> count{0};
    return count;
}

struct LookupPermit {
    LookupPermit() = default;
    LookupPermit(const LookupPermit&) = delete;
    LookupPermit& operator=(const LookupPermit&) = delete;
    LookupPermit(LookupPermit&&) = delete;
    LookupPermit& operator=(LookupPermit&&) = delete;

    ~LookupPermit() { lookup_threads().fetch_sub(1); }
};

// The blocking lookup a lookup thread runs: the configured resolver, else getaddrinfo.
std::expected<Endpoints, std::string>
lookup_blocking(const HostResolver& resolver, const std::string& host, std::uint16_t port) {
    if (!resolver) {
        asio::io_context context; // a synchronous resolve runs getaddrinfo on this thread
        tcp::resolver system(context);
        boost::system::error_code ec;
        const auto results = system.resolve(host, std::to_string(port), ec);
        if (ec) {
            return std::unexpected(ec.message());
        }
        Endpoints endpoints;
        endpoints.reserve(results.size());
        for (const auto& entry : results) {
            endpoints.push_back(entry.endpoint());
        }
        return endpoints;
    }
    std::expected<std::vector<std::string>, std::string> addresses;
    try {
        addresses = resolver(host, port);
    } catch (const std::exception& e) { // a throwing resolver must not end the process
        return std::unexpected(std::format("the resolver failed: {}", e.what()));
    } catch (...) {
        return std::unexpected(std::string("the resolver failed"));
    }
    if (!addresses) {
        return std::unexpected(std::move(addresses.error()));
    }
    Endpoints endpoints;
    for (const auto& text : *addresses) {
        boost::system::error_code ec;
        const auto address = asio::ip::make_address(text, ec);
        if (ec) {
            return std::unexpected(std::format("the resolver returned '{}', not an IP", text));
        }
        endpoints.emplace_back(address, port);
    }
    return endpoints;
}

// Waits for `lookup` to answer, at most `timeout`, polling with a backoff of 1 to 20 ms.
// A lookup can't be interrupted, so on a deadline or a cancellation it is left to finish on
// its own thread.
asio::awaitable<std::expected<Endpoints, Error>>
await_lookup(std::shared_ptr<Lookup> lookup, std::string host, std::chrono::milliseconds timeout) {
    using std::chrono::milliseconds;
    const auto deadline = Clock::now() + timeout;
    asio::steady_timer tick(co_await asio::this_coro::executor);
    milliseconds pause{1};
    std::optional<std::expected<Endpoints, std::string>> result;
    for (;;) {
        {
            const std::scoped_lock lock(lookup->mutex);
            result = lookup->result;
        }
        const auto now = Clock::now();
        if (result || now >= deadline) {
            break;
        }
        tick.expires_at(std::min(now + pause, deadline));
        (void)co_await tick.async_wait(kTuple);
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            co_return std::unexpected(make_error(Code::cancelled, "DNS lookup cancelled"));
        }
        pause = std::min(pause * 2, milliseconds{20});
    }
    if (!result) {
        co_return std::unexpected(
            make_error(Code::timeout,
                       std::format("cannot resolve '{}': no answer in {}", host, timeout),
                       "check the box's DNS"));
    }
    if (!*result) {
        co_return std::unexpected(
            make_error(Code::resolve,
                       std::format("cannot resolve '{}': {}", host, result->error()),
                       "check the host in base_url and the box's DNS"));
    }
    co_return std::move(**result);
}

} // namespace

asio::awaitable<std::expected<std::vector<tcp::endpoint>, Error>>
ClientCore::resolve(const std::string& host, std::uint16_t port) {
    const std::string key = std::format("{}:{}", host, port);
    std::shared_ptr<Lookup> lookup;
    bool start = false;
    {
        const std::scoped_lock lock(dns->mutex);
        if (auto hit = dns->cached(key)) {
            ++dns_hits;
            co_return std::move(*hit);
        }
        auto& running = dns->running[key];
        if (!running) {
            if (lookup_threads().fetch_add(1) >= kMaxLookups) {
                lookup_threads().fetch_sub(1);
                dns->running.erase(key);
                co_return std::unexpected(
                    make_error(Code::resolve,
                               std::format("cannot resolve '{}': {} DNS lookups already wait "
                                           "for an answer",
                                           host,
                                           kMaxLookups),
                               "check the box's DNS"));
            }
            running = std::make_shared<Lookup>();
            start = true;
        }
        lookup = running;
    }
    if (start) {
        ++dns_lookups; // lookups started: concurrent callers share one
        // A thread per lookup (at most kMaxLookups run): getaddrinfo can't be interrupted, so
        // one stalled host must not hold up another, and the client must not wait for it when
        // it is destroyed. The thread owns what it touches; it ends when the lookup does.
        try {
            std::thread([state = dns,
                         lookup,
                         key,
                         host,
                         port,
                         resolver = options.resolver,
                         ttl = options.dns_ttl] {
                const LookupPermit permit; // taken in resolve(), returned when the lookup ends
                auto answer = lookup_blocking(resolver, host, port);
                const std::scoped_lock lock(state->mutex);
                if (answer) {
                    state->store(key, *answer, ttl); // cached before it leaves `running`
                }
                state->running.erase(key);
                const std::scoped_lock answered(lookup->mutex);
                lookup->result = std::move(answer);
            }).detach();
        } catch (...) {                    // copying the resolver or starting the thread failed
            lookup_threads().fetch_sub(1); // no thread took the permit
            {
                const std::scoped_lock lock(dns->mutex);
                dns->running.erase(key);
            }
            co_return std::unexpected(
                make_error(Code::resolve, std::format("cannot start a DNS lookup for '{}'", host)));
        }
    }
    co_return co_await await_lookup(lookup, host, options.connect_timeout);
}

asio::awaitable<std::expected<void, Error>>
ClientCore::tunnel(beast::tcp_stream& stream, const Url& url, const Url& proxy) const {
    http::request<http::empty_body> req{http::verb::connect, url.authority(), 11};
    req.set(http::field::host, url.authority());
    req.set(http::field::user_agent, options.user_agent);
    if (!proxy.userinfo.empty()) {
        req.set(http::field::proxy_authorization, "Basic " + base64(proxy.userinfo));
    }
    stream.expires_after(options.connect_timeout);
    if (auto [ec, n] = co_await http::async_write(stream, req, kTuple); ec) {
        co_return std::unexpected(to_error(ec, "proxy CONNECT", Code::proxy));
    }
    beast::flat_buffer buffer;
    http::response_parser<http::empty_body> parser;
    parser.skip(true); // a CONNECT 2xx has no body: the tunnel starts right after the head
    if (auto [ec, n] = co_await http::async_read(stream, buffer, parser, kTuple); ec) {
        co_return std::unexpected(to_error(ec, "proxy CONNECT", Code::proxy));
    }
    const unsigned status = parser.get().result_int();
    if (status / 100 != 2) {
        co_return std::unexpected(make_error(
            Code::proxy,
            std::format(
                "proxy {} answered {} to CONNECT {}", proxy.authority(), status, url.authority()),
            status == 407 ? "put credentials in the proxy URL: http://user:pass@host:port" : ""));
    }
    if (buffer.size() != 0) {
        co_return std::unexpected(
            make_error(Code::proxy, "proxy sent bytes before the TLS handshake"));
    }
    co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::unique_ptr<TlsStream>, Error>>
ClientCore::handshake(beast::tcp_stream stream, const Url& url) {
    auto ctx = context();
    if (!ctx) {
        co_return std::unexpected(ctx.error());
    }
    auto tls = std::make_unique<TlsStream>(std::move(stream), **ctx);
    SSL* native = tls->native_handle();
    if (is_ip_literal(url.host)) {
        X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(native), url.host.c_str());
    } else {
        // SSL_set_tlsext_host_name() is a macro with a C cast; this is what it expands to.
        std::string sni = url.host;
        SSL_ctrl(native, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name, sni.data());
        SSL_set1_host(native, url.host.c_str());
    }
    {
        const std::scoped_lock lock(mutex);
        if (auto it = sessions.find(url.host); it != sessions.end()) {
            // A copy of its own: a handshake writes to the session it resumes, and other
            // connections may be resuming this one on other threads.
            if (const SessionPtr own(SSL_SESSION_dup(it->second.get())); own) {
                SSL_set_session(native, own.get());
            }
        }
    }
    tls->next_layer().expires_after(options.connect_timeout);
    auto [ec] = co_await tls->async_handshake(ssl::stream_base::client, kTuple);
    if (ec) {
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            co_return std::unexpected(make_error(Code::cancelled, "TLS handshake cancelled"));
        }
        if (const long verify = SSL_get_verify_result(native); verify != X509_V_OK) {
            co_return std::unexpected(make_error(Code::tls,
                                                 std::format("TLS certificate of {} rejected: {}",
                                                             url.host,
                                                             X509_verify_cert_error_string(verify)),
                                                 "set SSL_CERT_FILE to the CA that signed it"));
        }
        co_return std::unexpected(
            to_error(ec, std::format("TLS handshake with {}", url.host), Code::tls));
    }
    ++tls_handshakes;
    if (SSL_session_reused(native) != 0) {
        ++tls_resumed;
    }
    co_return tls;
}

asio::awaitable<std::expected<std::unique_ptr<Connection>, Error>>
ClientCore::connect(const Url& url,
                    const std::optional<Url>& proxy,
                    std::string key,
                    asio::execution_context* owner) {
    const Url& hop = proxy ? *proxy : url;
    auto endpoints = co_await resolve(hop.host, hop.port);
    if (!endpoints) {
        co_return std::unexpected(std::move(endpoints.error()));
    }
    auto socket = co_await detail::dial(
        std::move(*endpoints), options.happy_eyeballs_delay, options.connect_timeout);
    if (!socket) {
        if (proxy && socket.error().code == Code::connect) {
            socket.error().code = Code::proxy;
            socket.error().fix = "check HTTPS_PROXY / HTTP_PROXY";
        }
        co_return std::unexpected(std::move(socket.error()));
    }
    ++connects;
    tune_socket(*socket);
    beast::tcp_stream stream(std::move(*socket));
    bool late = false; // see Connection::late: each step has its own deadline
    auto deadline = Clock::now() + options.connect_timeout;
    if (proxy && url.tls) {
        if (auto ok = co_await tunnel(stream, url, *proxy); !ok) {
            co_return std::unexpected(std::move(ok.error()));
        }
        late = Clock::now() >= deadline;
        deadline = Clock::now() + options.connect_timeout;
    }
    if (url.tls) {
        auto tls = co_await handshake(std::move(stream), url);
        if (!tls) {
            co_return std::unexpected(std::move(tls.error()));
        }
        auto conn = std::make_unique<Connection>(std::move(key), url.host, owner, std::move(*tls));
        conn->late = late || Clock::now() >= deadline;
        co_return conn;
    }
    co_return std::make_unique<Connection>(std::move(key), url.host, owner, std::move(stream));
}

// ---- stream ------------------------------------------------------------------

struct Stream::Impl {
    Impl(std::shared_ptr<ClientCore> owner, std::unique_ptr<Connection> connection, bool head)
        : client(std::move(owner)), conn(std::move(connection)), head_request(head) {
        reset_parser();
    }

    // A fresh parser: at the start, and after each interim (1xx) response.
    void reset_parser() {
        parser = std::make_unique<Parser>();
        parser->header_limit(static_cast<std::uint32_t>(kHeaderLimit));
        parser->body_limit(boost::none); // streams are unbounded; request() caps the body
        if (head_request) {
            parser->skip(true);
        }
    }

    ~Impl() {
        if (!conn) {
            return;
        }
        // Bytes already buffered past this response belong to no request: never pool them.
        // A 101 switched the socket to another protocol: never HTTP again.
        if (!error && !conn->late && parser->is_done() && parser->keep_alive() &&
            conn->buffer.size() == 0 &&
            parser->get().result() != http::status::switching_protocols) {
            client->release(std::move(conn));
        } else {
            client->remember_session(*conn);
            conn->close();
        }
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    std::shared_ptr<ClientCore> client;
    std::unique_ptr<Connection> conn;
    using Parser = http::response_parser<http::buffer_body>;
    bool head_request;
    std::unique_ptr<Parser> parser;
    std::vector<Header> headers;
    std::string url;
    std::chrono::milliseconds idle_timeout{};
    std::chrono::milliseconds first_byte_timeout{}; // until the body's first byte
    bool body_started = false;
    std::optional<Error> error; // set once; every later read() returns it

    // Records the failure, closes the socket now (cancellation = close), returns the error.
    const Error& fail(Error why) {
        error = std::move(why);
        if (conn) {
            conn->close();
        }
        return *error;
    }
};

Stream::Stream(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {
}

Stream::Stream(Stream&&) noexcept = default;
Stream& Stream::operator=(Stream&&) noexcept = default;
Stream::~Stream() = default;

unsigned Stream::status() const noexcept {
    return impl_->parser->get().result_int();
}

const std::vector<Header>& Stream::headers() const noexcept {
    return impl_->headers;
}

const std::string& Stream::url() const noexcept {
    return impl_->url;
}

std::optional<std::uint64_t> Stream::content_length() const noexcept {
    const auto length = impl_->parser->content_length();
    return length ? std::optional<std::uint64_t>(*length) : std::nullopt;
}

asio::awaitable<std::expected<std::span<const char>, Error>> Stream::read() {
    Impl& s = *impl_;
    if (s.error) {
        co_return std::unexpected(*s.error);
    }
    if (!s.conn->body) {
        s.conn->body = std::make_unique<std::array<char, kReadBuffer>>();
    }
    auto& buffer = s.conn->buffer;
    while (!s.parser->is_done()) {
        auto& body = s.parser->get().body();
        body.data = s.conn->body->data();
        body.size = kReadBuffer;
        if (buffer.size() > 0) {
            boost::system::error_code ec;
            const std::size_t used = s.parser->put(buffer.data(), ec);
            buffer.consume(used);
            const std::size_t got = kReadBuffer - body.size;
            if (ec && ec != http::error::need_more && ec != http::error::need_buffer) {
                const Error& failed = s.fail(to_error(ec, "reading response body", Code::protocol));
                if (got == 0) {
                    co_return std::unexpected(failed);
                }
                // Deliver what arrived before the failure; the next read() reports it.
            }
            if (got > 0) {
                s.body_started = true;
                co_return std::span<const char>(s.conn->body->data(), got);
            }
            if (used > 0) {
                continue; // chunk framing parsed: maybe more is buffered
            }
        }
        // Framing that never completes (an endless chunk extension, say) must not grow the
        // buffer without bound just because its bytes keep the idle timeout alive.
        if (buffer.size() >= kHeaderLimit) {
            co_return std::unexpected(s.fail(make_error(
                Code::too_large, std::format("chunk framing over {} bytes", kHeaderLimit))));
        }
        // A raw read, so the idle timeout restarts on every byte, chunk framing included
        // (Beast's read_some waits under one deadline until it can parse something).
        s.conn->expires_after(s.body_started ? s.idle_timeout : s.first_byte_timeout);
        auto [ec, n] = co_await s.conn->with_stream([&](auto& stream) {
            return stream.async_read_some(buffer.prepare(kReadBuffer), kTuple);
        });
        s.conn->finished();
        buffer.commit(n);
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            co_return std::unexpected(
                s.fail(make_error(Code::cancelled, "response read cancelled")));
        }
        if (ec == asio::error::eof && n == 0) {
            s.parser->put_eof(ec); // ends a close-delimited body; anything else is cut short
        }
        if (ec) {
            co_return std::unexpected(
                s.fail(to_error(ec, "reading response body", Code::protocol)));
        }
    }
    co_return std::span<const char>{};
}

// ---- requests ------------------------------------------------------------------

asio::awaitable<std::expected<Stream, Error>>
ClientCore::open_once(std::shared_ptr<ClientCore> self, const Url& url, const Request& request) {
    // A line break in a header would end it and start another the caller never wrote (a key
    // read from a file with its newline, most often). Named, never sent.
    for (const auto& header : request.headers) {
        if (header.name.find_first_of("\r\n:") != std::string::npos ||
            header.value.find_first_of(std::string_view{"\r\n\0", 3}) != std::string::npos) {
            co_return std::unexpected(make_error(
                Code::bad_url,
                std::format("header '{}' holds a line break or a NUL", header.name.substr(0, 64)),
                "remove the line break from its value (a key read from a file keeps its newline)"));
        }
    }
    auto proxy = proxy_for(options.proxy, url);
    if (!proxy) {
        co_return std::unexpected(std::move(proxy.error()));
    }
    const std::optional<Url>& via = *proxy;
    const bool absolute_form = via.has_value() && !url.tls;
    http::request<http::string_body> req{
        to_verb(request.method),
        absolute_form ? std::format("{}{}", url.origin(), url.target) : url.target,
        11};
    req.set(http::field::host, host_header(url));
    req.set(http::field::user_agent, options.user_agent);
    for (const auto& header : request.headers) {
        // Proxy credentials come only from the proxy URL, and only reach the proxy.
        if (!iequals(header.name, "proxy-authorization")) {
            req.set(header.name, header.value);
        }
    }
    if (absolute_form && via && !via->userinfo.empty()) {
        req.set(http::field::proxy_authorization, "Basic " + base64(via->userinfo));
    }
    req.body() = request.body;
    if (!request.body.empty() || request.method == Method::post || request.method == Method::put ||
        request.method == Method::patch) {
        req.prepare_payload();
    }

    // Sockets belong to the io_context that created them: never lend one to another.
    const auto ex = co_await asio::this_coro::executor;
    asio::execution_context* const owner = &asio::query(ex, asio::execution::context);
    const std::string key = pool_key(url, via, owner);
    // A pooled connection the server closed meanwhile fails before any response byte. An
    // idempotent request is retried once on a fresh connection; a POST may have been
    // processed, so it is sent twice only when the caller opts in (Request::replay_unanswered).
    const bool replayable = request.method == Method::get || request.method == Method::head ||
                            request.method == Method::put || request.method == Method::delete_ ||
                            request.replay_unanswered;
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto conn = attempt == 0 ? take_idle(key) : nullptr;
        const bool was_reused = conn != nullptr;
        if (was_reused) {
            ++reused;
            conn->unused = false;
        } else {
            auto fresh = co_await connect(url, via, key, owner);
            if (!fresh) {
                co_return std::unexpected(std::move(fresh.error()));
            }
            conn = std::move(*fresh);
        }
        auto impl =
            std::make_unique<Stream::Impl>(self, std::move(conn), request.method == Method::head);
        impl->url = std::format("{}{}", url.origin(), url.target);
        impl->idle_timeout = request.idle_timeout;
        impl->first_byte_timeout = std::max(request.idle_timeout, request.first_byte_timeout);
        Connection& c = *impl->conn;
        c.expires_after(request.idle_timeout);
        auto [wec, wn] = co_await c.with_stream(
            [&](auto& stream) { return http::async_write(stream, req, kTuple); });
        c.finished();
        boost::system::error_code ec = wec;
        bool answered = false; // any response byte arrived: a replay could duplicate the request
        unsigned interim = 0;
        // The head, read in raw pieces and fed to the parser, so the idle timeout restarts
        // whenever bytes arrive (Beast's own reads wait for the whole head under one
        // deadline). Interim responses (100 Continue, 103 Early Hints) are skipped.
        while (!ec) {
            Stream::Impl::Parser& parser = *impl->parser;
            if (parser.is_header_done()) {
                const unsigned status = parser.get().result_int();
                if (status / 100 != 1 || status == 101) {
                    break;
                }
                if (++interim > kMaxInterim) {
                    ec = http::error::bad_status; // a peer looping on 1xx: give up
                    break;
                }
                impl->reset_parser();
                continue;
            }
            if (c.buffer.size() > 0) {
                const std::size_t used = parser.put(c.buffer.data(), ec);
                c.buffer.consume(used);
                if (ec == http::error::need_more) {
                    ec = {};
                } else if (ec || used > 0) {
                    continue;
                }
            }
            c.expires_after(answered ? request.idle_timeout : impl->first_byte_timeout);
            auto [rec, rn] = co_await c.with_stream([&](auto& stream) {
                return stream.async_read_some(c.buffer.prepare(kHeadRead), kTuple);
            });
            c.finished();
            c.buffer.commit(rn);
            answered = answered || rn > 0;
            ec = rec;
            if ((co_await asio::this_coro::cancellation_state).cancelled() !=
                asio::cancellation_type::none) {
                break;
            }
        }
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            co_return std::unexpected(impl->fail(make_error(Code::cancelled, "request cancelled")));
        }
        if (ec) {
            // Origin and path only: the query may carry an API key.
            const Error& failed =
                impl->fail(to_error(ec,
                                    std::format("{} {}{}",
                                                std::string_view(req.method_string()),
                                                url.origin(),
                                                without_query(url.target)),
                                    Code::protocol));
            if (replayable && was_reused && !answered && is_closed(ec)) {
                continue;
            }
            co_return std::unexpected(failed);
        }
        for (const auto& field : impl->parser->get()) {
            impl->headers.push_back(
                {.name = std::string(field.name_string()), .value = std::string(field.value())});
        }
        co_return Stream(std::move(impl));
    }
    co_return std::unexpected(make_error(Code::closed, "connection closed before the response"));
}

std::optional<std::string_view> find_header(std::span<const Header> headers,
                                            std::string_view name) {
    for (const auto& header : headers) {
        if (iequals(header.name, name)) {
            return header.value;
        }
    }
    return std::nullopt;
}

HttpsClient::HttpsClient(ClientOptions options)
    : impl_(std::make_shared<ClientCore>(std::move(options))) {
}

HttpsClient::~HttpsClient() = default;

ClientStats HttpsClient::stats() const {
    return {
        .dns_lookups = impl_->dns_lookups.load(),
        .dns_hits = impl_->dns_hits.load(),
        .connects = impl_->connects.load(),
        .reused = impl_->reused.load(),
        .tls_handshakes = impl_->tls_handshakes.load(),
        .tls_resumed = impl_->tls_resumed.load(),
    };
}

asio::awaitable<std::expected<Stream, Error>> HttpsClient::open(Request request) {
    auto url = parse_url(request.url);
    if (!url) {
        co_return std::unexpected(std::move(url.error()));
    }
    const Method original = request.method;
    for (unsigned redirects = 0;; ++redirects) {
        auto stream = co_await impl_->open_once(impl_, *url, request);
        if (!stream) {
            co_return stream;
        }
        const unsigned status = stream->status();
        const bool redirect =
            status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        const auto field = stream->impl_->parser->get()[http::field::location];
        const std::string_view location(field.data(), field.size());
        if (!request.follow_redirects || !redirect || location.empty()) {
            co_return stream;
        }
        if (redirects == impl_->options.max_redirects) {
            co_return std::unexpected(
                make_error(Code::too_many_redirects,
                           std::format("more than {} redirects", impl_->options.max_redirects)));
        }
        auto next_text = resolve_url(stream->url(), location);
        if (!next_text) {
            co_return std::unexpected(std::move(next_text.error()));
        }
        auto next = parse_url(*next_text);
        if (!next) {
            co_return std::unexpected(std::move(next.error()));
        }
        const bool cross_origin = next->origin() != url->origin();
        // A body is never sent to an origin it wasn't meant for, whatever the method.
        if (cross_origin && (original != Method::get || !request.body.empty())) {
            co_return std::unexpected(make_error(
                Code::redirect_refused,
                std::format("refused to follow a redirect of a request with a method other than "
                            "GET or with a body from {} to {}",
                            url->origin(),
                            next->origin()),
                "point base_url at the final address"));
        }
        // 303, and 301/302 after a POST (what every client does): retry as GET.
        if ((status == 303 && request.method != Method::head) ||
            ((status == 301 || status == 302) && request.method == Method::post)) {
            request.method = Method::get;
            request.body.clear();
            std::erase_if(request.headers, [](const Header& h) {
                return iequals(h.name, "content-type") || iequals(h.name, "content-length");
            });
        }
        if (cross_origin) {
            // Only headers known to carry no credential follow the request to another origin:
            // API keys hide under any name (x-api-key, x-goog-api-key, api-key, ...).
            std::erase_if(request.headers, [](const Header& h) {
                return std::ranges::none_of(
                    kCrossOriginSafe, [&](std::string_view safe) { return iequals(h.name, safe); });
            });
        }
        url = std::move(next);
        // `stream` dies here: its unread body closes that connection.
    }
}

asio::awaitable<std::expected<void, Error>> HttpsClient::warm(std::string url_text) {
    auto url = parse_url(url_text);
    if (!url) {
        co_return std::unexpected(std::move(url.error()));
    }
    auto proxy = proxy_for(impl_->options.proxy, *url);
    if (!proxy) {
        co_return std::unexpected(std::move(proxy.error()));
    }
    const auto ex = co_await asio::this_coro::executor;
    asio::execution_context* const owner = &asio::query(ex, asio::execution::context);
    std::string key = pool_key(*url, *proxy, owner);
    if (auto idle = impl_->take_idle(key)) {
        impl_->release(std::move(idle));
        co_return std::expected<void, Error>{};
    }
    auto conn = co_await impl_->connect(*url, *proxy, std::move(key), owner);
    if (!conn) {
        co_return std::unexpected(std::move(conn.error()));
    }
    if ((co_await asio::this_coro::cancellation_state).cancelled() !=
        asio::cancellation_type::none) {
        (*conn)->close();
        co_return std::unexpected(make_error(Code::cancelled, "pre-warm cancelled"));
    }
    if (!(*conn)->late) { // see Connection::late: never pooled
        (*conn)->unused = true;
        impl_->release(std::move(*conn));
    }
    co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<Response, Error>> HttpsClient::request(Request request) {
    const std::size_t limit = impl_->options.max_body;
    auto stream = co_await open(std::move(request));
    if (!stream) {
        co_return std::unexpected(std::move(stream.error()));
    }
    Response response{
        .status = stream->status(), .headers = stream->headers(), .body = {}, .url = stream->url()};
    if (const auto length = stream->content_length(); length && *length <= limit) {
        response.body.reserve(static_cast<std::size_t>(*length));
    }
    for (;;) {
        auto chunk = co_await stream->read();
        if (!chunk) {
            co_return std::unexpected(std::move(chunk.error()));
        }
        if (chunk->empty()) {
            break;
        }
        if (response.body.size() + chunk->size() > limit) {
            co_return std::unexpected(
                make_error(Code::too_large, std::format("response body over {} bytes", limit)));
        }
        response.body.append(chunk->data(), chunk->size());
    }
    co_return response;
}

asio::awaitable<std::expected<Response, Error>>
HttpsClient::stream(Request request, std::function<bool(std::span<const char>)> on_chunk) {
    auto stream = co_await open(std::move(request));
    if (!stream) {
        co_return std::unexpected(std::move(stream.error()));
    }
    Response response{
        .status = stream->status(), .headers = stream->headers(), .body = {}, .url = stream->url()};
    const bool success = response.status / 100 == 2;
    for (;;) {
        auto chunk = co_await stream->read();
        if (!chunk) {
            co_return std::unexpected(std::move(chunk.error()));
        }
        if (chunk->empty()) {
            break;
        }
        if (success) {
            const bool more = on_chunk(*chunk);
            // on_chunk may cancel this coroutine (the user pressed Esc): report it as an
            // error now, before awaiting again would throw.
            if ((co_await asio::this_coro::cancellation_state).cancelled() !=
                asio::cancellation_type::none) {
                co_return std::unexpected(make_error(Code::cancelled, "stream cancelled"));
            }
            if (!more) {
                break; // stream dies unread: its connection closes
            }
        } else {
            const auto room = kErrorBodyLimit - response.body.size();
            response.body.append(chunk->data(), std::min(room, chunk->size()));
            if (response.body.size() == kErrorBodyLimit) {
                break; // enough to explain the error; the unread rest closes the connection
            }
        }
    }
    co_return response;
}

} // namespace lol::net
