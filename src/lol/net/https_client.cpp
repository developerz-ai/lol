// GCC's -Wnull-dereference runs after inlining and, under -fsanitize=thread, fires inside Asio,
// Beast and libstdc++ headers (the false positive src/boost_impl.cpp is exempted from in
// CMakeLists.txt). It is silenced for header code only: this file's own code keeps the warning.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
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
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/error.hpp>
#include <boost/asio/ssl/stream.hpp>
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
#include <map>
#include <mutex>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#pragma GCC diagnostic pop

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
constexpr std::size_t kErrorBodyLimit = std::size_t{1} << 20U;
constexpr int kKeepAliveIdleSeconds = 30;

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

// True when an idle pooled socket is still usable: no EOF and no unexpected bytes.
bool idle_socket_alive(tcp::socket& socket) {
    char byte = 0;
    const auto n = ::recv(socket.native_handle(), &byte, 1, MSG_PEEK | MSG_DONTWAIT);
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

    Connection(std::string pool_key, std::string tls_host, Transport t)
        : key(std::move(pool_key)), host(std::move(tls_host)), transport(std::move(t)) {}

    std::string key;
    std::string host; // for the TLS session cache
    Transport transport;
    beast::flat_buffer buffer;
    std::unique_ptr<std::array<char, kReadBuffer>> body; // allocated on first body read
    Clock::time_point idle_since;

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

// Shared by the client and every open Stream (which returns its connection here).
struct ClientCore {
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

    struct DnsEntry {
        std::vector<tcp::endpoint> endpoints;
        Clock::time_point expires;
    };

    std::unordered_map<std::string, DnsEntry> dns;
    std::map<std::string, SessionPtr, std::less<>> sessions;
    std::optional<std::expected<ssl::context, Error>> tls_context; // built on first https use

    std::expected<ssl::context*, Error> context();
    std::unique_ptr<Connection> take_idle(const std::string& key);
    void release(std::unique_ptr<Connection> conn);
    void remember_session(Connection& conn);

    asio::awaitable<std::expected<std::vector<tcp::endpoint>, Error>>
    resolve(const std::string& host, std::uint16_t port);
    asio::awaitable<std::expected<std::unique_ptr<Connection>, Error>>
    connect(const Url& url, const std::optional<Url>& proxy, std::string key);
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
        ctx.add_verify_path(source->path, ec);
    }
    if (ec) {
        return std::unexpected(
            make_error(Code::tls,
                       std::format("cannot load CA certificates from '{}': {}",
                                   source ? source->path : "OpenSSL defaults",
                                   ec.message()),
                       "set SSL_CERT_FILE or [network] ca_file to a PEM CA bundle"));
    }
    return ctx;
}

std::string pool_key(const Url& url, const std::optional<Url>& proxy) {
    return std::format("{}|{}", url.origin(), proxy ? proxy->authority() : "");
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

std::unique_ptr<Connection> ClientCore::take_idle(const std::string& key) {
    for (;;) {
        std::unique_ptr<Connection> conn;
        {
            const std::scoped_lock lock(mutex);
            const auto it = pool.find(key);
            if (it == pool.end() || it->second.empty()) {
                return nullptr;
            }
            conn = std::move(it->second.back()); // most recently used first
            it->second.pop_back();
        }
        // The liveness probe is a syscall: made outside the lock.
        if (Clock::now() - conn->idle_since < options.pool_idle_timeout &&
            idle_socket_alive(conn->tcp().socket())) {
            return conn;
        }
        remember_session(*conn);
        conn->close();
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
    sessions.insert_or_assign(conn.host, std::move(session));
}

void ClientCore::release(std::unique_ptr<Connection> conn) {
    remember_session(*conn);
    conn->idle_since = Clock::now();
    std::unique_ptr<Connection> evicted;
    {
        const std::scoped_lock lock(mutex);
        auto& idle = pool[conn->key];
        idle.push_back(std::move(conn));
        if (idle.size() > options.max_idle_per_host) {
            evicted = std::move(idle.front());
            idle.pop_front();
        }
    }
    if (evicted) {
        evicted->close();
    }
}

asio::awaitable<std::expected<std::vector<tcp::endpoint>, Error>>
ClientCore::resolve(const std::string& host, std::uint16_t port) {
    const std::string key = std::format("{}:{}", host, port);
    {
        const std::scoped_lock lock(mutex);
        if (auto it = dns.find(key); it != dns.end() && it->second.expires > Clock::now()) {
            ++dns_hits;
            co_return it->second.endpoints;
        }
    }
    tcp::resolver resolver(co_await asio::this_coro::executor);
    auto [ec, results] = co_await resolver.async_resolve(host, std::to_string(port), kTuple);
    if ((co_await asio::this_coro::cancellation_state).cancelled() !=
        asio::cancellation_type::none) {
        co_return std::unexpected(make_error(Code::cancelled, "DNS lookup cancelled"));
    }
    if (ec) {
        co_return std::unexpected(
            make_error(Code::resolve,
                       std::format("cannot resolve '{}': {}", host, ec.message()),
                       "check the host in base_url and the box's DNS"));
    }
    ++dns_lookups;
    std::vector<tcp::endpoint> endpoints;
    endpoints.reserve(results.size());
    for (const auto& entry : results) {
        endpoints.push_back(entry.endpoint());
    }
    {
        const std::scoped_lock lock(mutex);
        dns.insert_or_assign(
            key, DnsEntry{.endpoints = endpoints, .expires = Clock::now() + options.dns_ttl});
    }
    co_return endpoints;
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
            SSL_set_session(native, it->second.get());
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
            co_return std::unexpected(
                make_error(Code::tls,
                           std::format("TLS certificate of {} rejected: {}",
                                       url.host,
                                       X509_verify_cert_error_string(verify)),
                           "set SSL_CERT_FILE or [network] ca_file to the CA that signed it"));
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
ClientCore::connect(const Url& url, const std::optional<Url>& proxy, std::string key) {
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
    if (proxy && url.tls) {
        if (auto ok = co_await tunnel(stream, url, *proxy); !ok) {
            co_return std::unexpected(std::move(ok.error()));
        }
    }
    if (url.tls) {
        auto tls = co_await handshake(std::move(stream), url);
        if (!tls) {
            co_return std::unexpected(std::move(tls.error()));
        }
        co_return std::make_unique<Connection>(std::move(key), url.host, std::move(*tls));
    }
    co_return std::make_unique<Connection>(std::move(key), url.host, std::move(stream));
}

// ---- stream ------------------------------------------------------------------

struct Stream::Impl {
    Impl(std::shared_ptr<ClientCore> owner, std::unique_ptr<Connection> connection)
        : client(std::move(owner)), conn(std::move(connection)) {
        parser.header_limit(static_cast<std::uint32_t>(kHeaderLimit));
        parser.body_limit(boost::none); // streams are unbounded; request() caps the body
    }

    ~Impl() {
        if (!conn) {
            return;
        }
        if (!error && parser.is_done() && parser.keep_alive()) {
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
    http::response_parser<http::buffer_body> parser;
    std::vector<Header> headers;
    std::string url;
    std::chrono::milliseconds idle_timeout{};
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
    return impl_->parser.get().result_int();
}

const std::vector<Header>& Stream::headers() const noexcept {
    return impl_->headers;
}

const std::string& Stream::url() const noexcept {
    return impl_->url;
}

std::optional<std::uint64_t> Stream::content_length() const noexcept {
    const auto length = impl_->parser.content_length();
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
    while (!s.parser.is_done()) {
        auto& body = s.parser.get().body();
        body.data = s.conn->body->data();
        body.size = kReadBuffer;
        s.conn->tcp().expires_after(s.idle_timeout);
        // read_some, not read: hand over whatever arrived instead of waiting to fill 64 KB.
        auto [ec, n] = co_await s.conn->with_stream([&](auto& stream) {
            return http::async_read_some(stream, s.conn->buffer, s.parser, kTuple);
        });
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            co_return std::unexpected(
                s.fail(make_error(Code::cancelled, "response read cancelled")));
        }
        const std::size_t got = kReadBuffer - body.size;
        if (ec && ec != http::error::need_buffer) {
            const Error& failed = s.fail(to_error(ec, "reading response body", Code::protocol));
            if (got == 0) {
                co_return std::unexpected(failed);
            }
            // Deliver what arrived before the failure; the next read() reports it.
        }
        if (got > 0) {
            co_return std::span<const char>(s.conn->body->data(), got);
        }
    }
    co_return std::span<const char>{};
}

// ---- requests ------------------------------------------------------------------

asio::awaitable<std::expected<Stream, Error>>
ClientCore::open_once(std::shared_ptr<ClientCore> self, const Url& url, const Request& request) {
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
    if (absolute_form && via && !via->userinfo.empty()) {
        req.set(http::field::proxy_authorization, "Basic " + base64(via->userinfo));
    }
    for (const auto& header : request.headers) {
        req.set(header.name, header.value);
    }
    req.body() = request.body;
    if (!request.body.empty() || request.method == Method::post || request.method == Method::put ||
        request.method == Method::patch) {
        req.prepare_payload();
    }

    const std::string key = pool_key(url, via);
    // A pooled connection the server closed meanwhile fails before any response
    // byte; that is retried once on a fresh connection.
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto conn = attempt == 0 ? take_idle(key) : nullptr;
        const bool was_reused = conn != nullptr;
        if (was_reused) {
            ++reused;
        } else {
            auto fresh = co_await connect(url, via, key);
            if (!fresh) {
                co_return std::unexpected(std::move(fresh.error()));
            }
            conn = std::move(*fresh);
        }
        auto impl = std::make_unique<Stream::Impl>(self, std::move(conn));
        impl->url = std::format("{}{}", url.origin(), url.target);
        impl->idle_timeout = request.idle_timeout;
        if (request.method == Method::head) {
            impl->parser.skip(true);
        }
        Connection& c = *impl->conn;
        c.tcp().expires_after(request.idle_timeout);
        auto [wec, wn] = co_await c.with_stream(
            [&](auto& stream) { return http::async_write(stream, req, kTuple); });
        boost::system::error_code ec = wec;
        if (!ec) {
            c.tcp().expires_after(request.idle_timeout);
            auto [rec, rn] = co_await c.with_stream([&](auto& stream) {
                return http::async_read_header(stream, c.buffer, impl->parser, kTuple);
            });
            ec = rec;
        }
        if ((co_await asio::this_coro::cancellation_state).cancelled() !=
            asio::cancellation_type::none) {
            co_return std::unexpected(impl->fail(make_error(Code::cancelled, "request cancelled")));
        }
        if (ec) {
            const Error& failed = impl->fail(
                to_error(ec,
                         std::format("{} {}", std::string_view(req.method_string()), impl->url),
                         Code::protocol));
            if (was_reused && is_closed(ec) && c.buffer.size() == 0) {
                continue;
            }
            co_return std::unexpected(failed);
        }
        for (const auto& field : impl->parser.get()) {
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
        const auto field = stream->impl_->parser.get()[http::field::location];
        const std::string_view location(field.data(), field.size());
        if (!request.follow_redirects || !redirect || location.empty()) {
            co_return stream;
        }
        if (redirects == impl_->options.max_redirects) {
            co_return std::unexpected(make_error(Code::too_many_redirects,
                                                 std::format("more than {} redirects, last to {}",
                                                             impl_->options.max_redirects,
                                                             location)));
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
        if (cross_origin && original != Method::get) {
            co_return std::unexpected(make_error(
                Code::redirect_refused,
                std::format("refused to follow a redirect of a non-GET request from {} to {}",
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
        if (cross_origin) { // credentials never leave the origin they were meant for
            std::erase_if(request.headers, [](const Header& h) {
                return iequals(h.name, "authorization") || iequals(h.name, "x-api-key") ||
                       iequals(h.name, "cookie") || iequals(h.name, "proxy-authorization");
            });
        }
        url = std::move(next);
        // `stream` dies here: its unread body closes that connection.
    }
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
            if (!on_chunk(*chunk)) {
                break; // stream dies unread: its connection closes
            }
        } else {
            const auto room = kErrorBodyLimit - std::min(kErrorBodyLimit, response.body.size());
            response.body.append(chunk->data(), std::min(room, chunk->size()));
        }
    }
    co_return response;
}

} // namespace lol::net
