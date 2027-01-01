#include "lol/net/https_client.hpp"

#include "lol/net/ca.hpp"
#include "lol/net/decode.hpp"
#include "lol/net/dial.hpp"
#include "lol/net/url.hpp"
#include "lol/os/process.hpp"
#include "lol/os/trust.hpp"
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
#include <boost/beast/http/error.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <deque>
#include <format>
#include <functional>
#include <limits>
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
using Parser = http::response_parser<http::buffer_body>;

constexpr auto kTuple = asio::as_tuple(asio::use_awaitable);
constexpr std::size_t kReadBuffer = std::size_t{64} << 10U;
constexpr std::size_t kHeaderLimit = std::size_t{64} << 10U;
constexpr std::size_t kHeadRead = std::size_t{4} << 10U; // one raw read while awaiting the head
constexpr std::size_t kErrorBodyLimit = std::size_t{1} << 20U;
constexpr std::size_t kFirstWrite = std::size_t{16} << 10U; // one TLS record: head and body start
constexpr std::size_t kMaxWrite = std::size_t{1} << 20U;    // offered to the socket at once
// A peer that is gone (a Wi-Fi that dropped, a NAT that forgot) is noticed by the kernel alone
// while a model thinks: asked after 30 s of silence, then every 10 s, given up once nothing has
// come back for 90 s, what was sent and never acknowledged included.
constexpr int kKeepAliveIdleSeconds = 30;
constexpr int kKeepAliveEverySeconds = 10;
constexpr unsigned kGoneAfterMs = 90'000;
// A peer that is there was heard kKeepAliveIdleSeconds ago at most, and a round trip.
constexpr std::chrono::seconds kHeardLately{kKeepAliveIdleSeconds + 5};
// How long before the server closes an idle connection it is no longer used: a request takes a
// while to get there.
constexpr std::chrono::seconds kBeforeItCloses{1};
// The clock that counts sleep and the one that does not differ by no more while a machine is awake.
constexpr std::chrono::seconds kAsleep{1};
constexpr std::size_t kMaxIdleTotal = 64;      // idle sockets across every origin
constexpr std::size_t kMaxCachedSessions = 64; // TLS sessions, one per host
constexpr int kMaxLoads = 10;                  // of CA files that change as they are read
constexpr std::size_t kMaxDnsEntries = 256;
constexpr std::size_t kMaxLookups = 32; // lookup threads alive in the process
constexpr unsigned kMaxInterim = 8;     // 1xx heads before the final one

constexpr std::array<std::string_view, 6> kCrossOriginSafe = {
    "accept", "accept-encoding", "accept-language", "cache-control", "content-type", "user-agent"};

struct SessionFree {
    void operator()(SSL_SESSION* session) const noexcept { SSL_SESSION_free(session); }
};

using SessionPtr = std::unique_ptr<SSL_SESSION, SessionFree>;

struct ChainFree {
    void operator()(STACK_OF(X509) * chain) const noexcept { OSSL_STACK_OF_X509_free(chain); }
};

using Chain = std::unique_ptr<STACK_OF(X509), ChainFree>;

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

std::string_view name_of(Method method) {
    switch (method) {
    case Method::get:
        return "GET";
    case Method::head:
        return "HEAD";
    case Method::post:
        return "POST";
    case Method::put:
        return "PUT";
    case Method::patch:
        return "PATCH";
    case Method::delete_:
        return "DELETE";
    }
    return "GET";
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

// The kernel gave up on a peer that went silent (kGoneAfterMs), and names the last it heard of it.
bool is_gone(const boost::system::error_code& ec) {
    return ec == asio::error::timed_out || ec == asio::error::host_unreachable ||
           ec == asio::error::network_unreachable;
}

Error to_error(const boost::system::error_code& ec, std::string_view what, Code fallback) {
    if (ec == beast::error::timeout) {
        return make_error(Code::timeout, std::format("{}: timed out", what));
    }
    // A timeout like lol's own, not a close: the server may have worked on what was sent.
    if (is_gone(ec)) {
        return make_error(Code::timeout, std::format("{}: {}", what, ec.message()));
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
    if (&ec.category() == &asio::error::get_ssl_category()) {
        return make_error(Code::tls, std::format("{}: broken TLS ({})", what, ec.message()));
    }
    return make_error(fallback, std::format("{}: {}", what, ec.message()));
}

// True when an idle pooled socket is still usable: not closed by the peer, and no unexpected bytes.
// A connection that was opened and never used (a pre-warm) may hold the TLS 1.3 session tickets the
// server sent after the handshake, which look like any other record from outside OpenSSL: bytes are
// expected there, and the next request's read takes them in.
bool idle_socket_alive(tcp::socket& socket, bool unused_tls) {
    if (os::peer_closed(socket.native_handle())) {
        return false;
    }
    char byte = 0;
    const auto n = ::recv(socket.native_handle(), &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n == 1) {
        return unused_tls;
    }
    return n < 0 && errno == EAGAIN; // EWOULDBLOCK is the same value on Linux
}

// The `timeout=5` of a reply's Keep-Alive header, in seconds: how long the server keeps the
// connection once it is idle.
std::optional<std::chrono::seconds> keep_alive_of(std::string_view header) {
    constexpr std::string_view kKey = "timeout=";
    const auto at = header.find(kKey);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    header.remove_prefix(at + kKey.size());
    unsigned seconds = 0;
    const auto read = std::from_chars(header.data(), header.data() + header.size(), seconds);
    return read.ec == std::errc{} ? std::optional(std::chrono::seconds{seconds}) : std::nullopt;
}

void tune_socket(tcp::socket& socket) {
    boost::system::error_code ec; // tuning is best effort: a socket without it still works
    socket.set_option(tcp::no_delay(true), ec);
    socket.set_option(asio::socket_base::keep_alive(true), ec);
    os::notice_when_gone(
        socket.native_handle(), kKeepAliveIdleSeconds, kKeepAliveEverySeconds, kGoneAfterMs);
}

} // namespace

// ---- connection ---------------------------------------------------------------

namespace {

// Whether the user named the certificates to trust: then it is those and no others.
bool named(const ClientOptions& options) {
    return !options.ca_file.empty() || names_ca(std::getenv);
}

} // namespace

namespace detail {

struct Connection {
    // Plain TCP, or TLS over it (heap-held: an SSL stream is not cheaply movable).
    using Transport = std::variant<beast::tcp_stream, std::unique_ptr<TlsStream>>;

    Connection(std::string pool_key,
               std::string tls_host,
               asio::execution_context* context,
               tcp::socket socket)
        : key(std::move(pool_key))
        , owner(context)
        , host(std::move(tls_host))
        , transport(std::in_place_type<beast::tcp_stream>, std::move(socket)) {}

    std::string key;
    asio::execution_context* owner;          // the io_context whose services run this socket
    std::string host;                        // for the TLS session cache
    std::shared_ptr<ssl::context> trusted{}; // what the transport below began with
    std::size_t trust_age = 0;               // ClientCore::trust_age, then
    Transport transport;
    beast::flat_buffer buffer;
    std::unique_ptr<std::array<char, kReadBuffer>> body;    // allocated on first body read
    std::chrono::nanoseconds idle_since{};                  // ClientOptions::since_boot
    Clock::time_point idle_from{};                          // the same moment, sleep not counted
    std::chrono::seconds kept_for = std::chrono::hours{24}; // idle, by the server's own word
    Clock::time_point deadline = Clock::time_point::max();
    // Never pooled. An operation ended past its deadline: Beast's timeout handler for it may still
    // be queued on that request's strand and reads the stream's state when it runs, and on a pooled
    // connection the next request's strand writes that state. Or half a request went out on it.
    bool unfit = false;
    bool unused = false; // warmed, no request sent on it yet
    bool seen = false;   // its chain was looked through for what the keychain denies

    void expires_after(std::chrono::milliseconds timeout) {
        deadline = Clock::now() + timeout; // not after Beast's own
        tcp().expires_after(timeout);
    }

    // After every operation expires_after() covered.
    void finished() { unfit = unfit || Clock::now() >= deadline; }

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

    // Into the pool. Its read buffers, 128 KiB, wait for no reply there.
    void rest(std::chrono::nanoseconds now) {
        idle_since = now;
        idle_from = Clock::now();
        body.reset();
        buffer.shrink_to_fit(); // empty: a connection with bytes left over is never pooled
    }

    // Whether the machine slept since rest().
    [[nodiscard]] bool slept(std::chrono::nanoseconds now) const {
        return (now - idle_since) - (Clock::now() - idle_from) > kAsleep;
    }

    // Puts TLS over the plain socket; the handshake is the caller's.
    void start_tls(std::shared_ptr<ssl::context> context) {
        auto tls = std::make_unique<TlsStream>(std::move(tcp()), *context);
        transport = std::move(tls);
        trusted = std::move(context);
    }

    void close() {
        boost::system::error_code ignored; // the socket is being thrown away
        tcp().socket().close(ignored);
    }
};

} // namespace detail

using detail::Connection;

namespace {

// Asked as `is_cancelled(co_await asio::this_coro::cancellation_state)`: every other co_await of a
// cancelled coroutine throws.
bool is_cancelled(const asio::cancellation_state& state) {
    return state.cancelled() != asio::cancellation_type::none;
}

// `step`, with the exception of a cancelled one as its error: when the cancel comes together with
// the end of a connect or a handshake, that one succeeds and the next co_await throws.
template <class T>
asio::awaitable<std::expected<T, Error>>
or_cancelled(asio::awaitable<std::expected<T, Error>> step) {
    try {
        co_return co_await std::move(step);
    } catch (const boost::system::system_error& e) {
        if (e.code() != asio::error::operation_aborted) {
            throw;
        }
    }
    co_return std::unexpected(make_error(Code::cancelled, "request cancelled"));
}

// Sends `head`, then `body`; no error once all of it was handed to the socket, a cancellation that
// arrived with the last piece included. The timeout restarts with each piece the socket takes, so
// a long history on a slow uplink is not taken for a dead peer.
asio::awaitable<boost::system::error_code> write_all(Connection& c,
                                                     std::string_view head,
                                                     std::string_view body,
                                                     std::chrono::milliseconds timeout) {
    for (std::string_view left : {head, body}) {
        while (!left.empty()) {
            if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
                co_return asio::error::operation_aborted;
            }
            const asio::const_buffer piece(left.data(), std::min(left.size(), kMaxWrite));
            c.expires_after(timeout);
            auto awaited = co_await c.with_stream(
                [&](auto& stream) { return stream.async_write_some(piece, kTuple); });
            auto& [ec, n] = awaited;
            c.finished();
            left.remove_prefix(n);
            if (ec) {
                co_return ec;
            }
        }
    }
    co_return boost::system::error_code{};
}

// One read of at most `max` bytes into the connection's buffer; how many came.
asio::awaitable<std::pair<boost::system::error_code, std::size_t>> read_raw(Connection& c,
                                                                            std::size_t max) {
    auto awaited = co_await c.with_stream(
        [&](auto& stream) { return stream.async_read_some(c.buffer.prepare(max), kTuple); });
    auto& [ec, n] = awaited;
    c.finished();
    c.buffer.commit(n);
    co_return std::pair{ec, n};
}

// What a header's name is made of (RFC 9110 § 5.6.2).
bool is_name_char(char c) {
    constexpr std::string_view kMarks = "!#$%&'*+-.^_`|~";
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           kMarks.contains(c);
}

// Whether a header can be written as it is. A line break in one would end it and start another
// the caller never wrote (a key read from a file with its newline, most often). The error never
// shows the value, and of a bad name only its start: the rest may be a value put into the name.
std::expected<void, Error> check_header(std::string_view name, std::string_view value) {
    constexpr std::size_t kShown = 64;
    const std::string_view start(name.begin(), std::ranges::find_if_not(name, is_name_char));
    if (start.empty() || start.size() != name.size()) {
        return std::unexpected(
            make_error(Code::bad_url,
                       std::format("a header's name is empty or holds a character no name may "
                                   "have, after '{}'",
                                   start.substr(0, kShown)),
                       "write its name and its value apart, with no space or colon in the name"));
    }
    if (value.find_first_of(std::string_view{"\r\n\0", 3}) != std::string_view::npos) {
        return std::unexpected(make_error(
            Code::bad_url,
            std::format("header '{}' holds a line break or a NUL", start.substr(0, kShown)),
            "remove the line break from its value (a key read from a file keeps its newline)"));
    }
    return {};
}

// A request's head as it goes on the wire. `headers` replace the defaults (Host, User-Agent) and
// each other by name, the last one wins; the framing of the body is the client's alone.
std::expected<std::string, Error> head_of(const Request& request,
                                          std::string_view target,
                                          std::string_view host,
                                          std::string_view user_agent,
                                          std::string_view proxy_authorization) {
    std::vector<std::pair<std::string_view, std::string_view>> fields{{"Host", host},
                                                                      {"User-Agent", user_agent}};
    const auto set = [&fields](std::string_view name, std::string_view value) {
        std::erase_if(fields, [&](const auto& field) { return iequals(field.first, name); });
        fields.emplace_back(name, value);
    };
    for (const auto& [name, value] : request.headers) {
        // Proxy credentials come only from the proxy URL, and only reach the proxy.
        if (!iequals(name, "proxy-authorization") && !iequals(name, "content-length") &&
            !iequals(name, "transfer-encoding")) {
            set(name, value);
        }
    }
    if (!proxy_authorization.empty()) {
        set("Proxy-Authorization", proxy_authorization);
    }
    std::string length;
    if (!request.body.empty() || request.method == Method::post || request.method == Method::put ||
        request.method == Method::patch) {
        length = std::to_string(request.body.size());
        set("Content-Length", length);
    }
    std::string head = std::format("{} {} HTTP/1.1\r\n", name_of(request.method), target);
    for (const auto& [name, value] : fields) {
        if (auto ok = check_header(name, value); !ok) {
            return std::unexpected(std::move(ok.error()));
        }
        head.append(name).append(": ").append(value).append("\r\n");
    }
    head += "\r\n";
    return head;
}

} // namespace

// ---- client --------------------------------------------------------------------

namespace detail {

using Endpoints = std::vector<tcp::endpoint>;

// What a call that cannot be interrupted will say, made on a thread of its own that may outlive the
// client. Callers arriving while it runs wait for it instead of starting another, so a service that
// stalls never piles up work. They poll: the thread never touches a caller's io_context.
template <typename T>
struct Answer {
    std::mutex mutex;
    std::optional<std::expected<T, std::string>> result;
};

using Lookup = Answer<Endpoints>; // one per host:port at a time

// What the keychain comes to for TLS servers.
struct Keychain {
    std::vector<std::shared_ptr<X509>> trusted; // a chain may end at each
    std::vector<std::shared_ptr<X509>> denied;  // no chain may hold one
};

// The DNS cache and the running lookups. Shared with the lookup threads, which outlive the
// client when getaddrinfo stalls: nothing here refers back to the client.
struct DnsState {
    struct Entry {
        Endpoints endpoints; // in the order they are dialled
        std::chrono::nanoseconds expires;
    };

    std::mutex mutex; // guards both maps
    std::unordered_map<std::string, Entry> cache;
    std::unordered_map<std::string, std::shared_ptr<Lookup>> running;

    // Under `mutex`.
    std::optional<Endpoints> cached(const std::string& key, std::chrono::nanoseconds now) const {
        if (auto it = cache.find(key); it != cache.end() && it->second.expires > now) {
            return it->second.endpoints;
        }
        return std::nullopt;
    }

    // Under `mutex`.
    void store(const std::string& key, Endpoints endpoints, std::chrono::nanoseconds expires) {
        if (const auto old = cache.find(key); old != cache.end()) {
            put_first(endpoints, old->second.endpoints.front());
        } else if (cache.size() >= kMaxDnsEntries) {
            cache.erase(std::ranges::min_element(
                cache, {}, [](const auto& entry) { return entry.second.expires; }));
        }
        cache.insert_or_assign(key, Entry{.endpoints = std::move(endpoints), .expires = expires});
    }

    // The one that answered is dialled first from now on: with a dead IPv6 every new connection
    // would pay the head start its address is given.
    void answered(const std::string& key, const tcp::endpoint& endpoint) {
        const std::scoped_lock lock(mutex);
        if (const auto it = cache.find(key); it != cache.end()) {
            put_first(it->second.endpoints, endpoint);
        }
    }

    // None answered: the name may have moved, so the next try asks for it again.
    void forget(const std::string& key) {
        const std::scoped_lock lock(mutex);
        cache.erase(key);
    }

private:
    static void put_first(Endpoints& endpoints, const tcp::endpoint& endpoint) {
        const auto it = std::ranges::find(endpoints, endpoint);
        if (it != endpoints.end()) {
            std::rotate(endpoints.begin(), it, std::next(it));
        }
    }
};

// The sets of certificates that a server's is held against, in the order they are asked.
enum class Roots : std::uint8_t {
    directory, // the distro's, by subject hash: read one at a time, as servers ask for them
    bundle,    // one file, parsed whole: over 10 ms
    keychain,  // the bundle, and what the user and the administrator of a Mac trust
};
constexpr std::array kRoots{Roots::directory, Roots::bundle, Roots::keychain};

// What checks a server against one of them; nullopt: there is no such set here.
using Context = std::expected<std::optional<ssl::context>, Error>;

// Shared by the client and every open Stream (which returns its connection here).
struct ClientCore : std::enable_shared_from_this<ClientCore> {
    explicit ClientCore(ClientOptions opts) : options(std::move(opts)) {
        if (options.user_agent.empty()) {
            options.user_agent = std::format("lol/{}", kVersion);
        }
        if (!options.since_boot) {
            options.since_boot = os::since_boot;
        }
        if (named(options)) {
            options.trust_records = nullptr;
        } else if (!options.trust_records) {
            options.trust_records = os::kTrustReader;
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

    // Each built when first asked, and again once its files changed: who waits for a server that
    // nobody vouches for adds its CA meanwhile. Connections hold on to the one they began with.
    struct Made {
        std::shared_ptr<Context> context; // null until then
        std::string files;                // bundle_files() before it was read
    };

    std::array<Made, kRoots.size()> contexts;
    // One more each time the files were read again: what the ones before vouched for, a TLS session
    // or a resting connection, goes with them. They may lack that CA on purpose now.
    std::size_t trust_age = 0;
    std::shared_ptr<Answer<Keychain>> keychain; // asked once: null until then
    Clock::time_point keychain_until;           // what is vouched for waits no longer for it
    bool warned = false;                        // warn_once
    // The set that vouched last, asked first. Never a verdict: a server is refused when every set
    // refuses it, so one bad site costs no other anything.
    Roots vouched = Roots::directory;
    std::unordered_set<const asio::execution_context*> watched; // contexts with a PoolService
    std::unordered_set<std::string> endless; // pool keys whose bodies did not end (end_wait)
    std::shared_ptr<DnsState> dns = std::make_shared<DnsState>();

    // nullptr: there is no such set here.
    asio::awaitable<std::expected<std::shared_ptr<ssl::context>, Error>> trust(Roots roots);
    std::shared_ptr<Answer<Keychain>> ask_keychain();
    // Whether the chain of `conn` holds a certificate the keychain denies; nullopt: it has not
    // answered yet. Then the connection stays one to look at.
    std::optional<bool> denies(Connection& conn);
    // The same of a chain that every set refused, or of who signed it. The keychain is one of them,
    // so it has answered.
    bool denies(const Chain& refused);
    // Before the first byte of a request goes out on `conn`: an error when its chain is denied.
    asio::awaitable<std::expected<void, Error>> look_at(Connection& conn);
    void warn_once(const std::string& why); // ClientOptions::denials_unseen
    // `again`: the request may be sent a second time (ClientOptions::pool_idle_most).
    std::unique_ptr<Connection> take_idle(const std::string& key, bool again);
    void release(std::unique_ptr<Connection> conn); // used: idle from now on
    void keep(std::unique_ptr<Connection> conn);    // into the pool, as old as it is
    void collect_stale(std::vector<std::unique_ptr<Connection>>& out);
    void discard(std::vector<std::unique_ptr<Connection>>& conns);
    void remember_session(Connection& conn);

    // Whether what is trusted now vouches for `conn`, too. Under `mutex`.
    [[nodiscard]] bool still_trusted(Connection& conn) const {
        return conn.tls() == nullptr || conn.trust_age == trust_age;
    }

    // Whether the end of a body is worth a wait (ClientOptions::end_wait) on connections of `key`.
    bool ends_bodies(const std::string& key) {
        const std::scoped_lock lock(mutex);
        return !endless.contains(key);
    }

    void never_ends(const std::string& key) {
        const std::scoped_lock lock(mutex);
        endless.insert(key);
    }

    void forget_context(const asio::execution_context* context);

    asio::awaitable<std::expected<std::vector<tcp::endpoint>, Error>>
    resolve(const std::string& host, std::uint16_t port);
    asio::awaitable<std::expected<std::unique_ptr<Connection>, Error>>
    connect(const Url& url,
            const std::optional<Url>& proxy,
            std::string key,
            asio::execution_context* owner);
    asio::awaitable<std::expected<std::unique_ptr<Connection>, Error>>
    connect_once(const Url& url,
                 const std::optional<Url>& proxy,
                 std::string key,
                 asio::execution_context* owner,
                 std::shared_ptr<ssl::context> trusted,
                 Chain& refused);
    asio::awaitable<std::expected<void, Error>>
    tunnel(Connection& conn, const Url& url, const Url& proxy) const;
    asio::awaitable<std::expected<void, Error>> handshake(Connection& conn,
                                                          const Url& url,
                                                          std::shared_ptr<ssl::context> trusted,
                                                          Chain& refused);
    asio::awaitable<std::expected<Stream, Error>>
    open_once(std::shared_ptr<ClientCore> self, const Url& url, const Request& request);
};

} // namespace detail

using detail::Answer;
using detail::ClientCore;
using detail::Context;
using detail::Keychain;
using detail::Roots;

namespace {

ssl::context client_context() {
    ssl::context ctx(ssl::context::tls_client);
    SSL_CTX* native = ctx.native_handle();
    SSL_CTX_set_min_proto_version(native, TLS1_2_VERSION);
    SSL_CTX_set_session_cache_mode(native,
                                   SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL_STORE);
    static constexpr std::array<unsigned char, 9> kAlpn = {
        8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
    SSL_CTX_set_alpn_protos(native, kAlpn.data(), kAlpn.size());
    ctx.set_verify_mode(ssl::verify_peer);
    return ctx;
}

std::optional<ssl::context> make_directory_context(const ClientOptions& options) {
    std::optional<std::string> dir;
    if (!options.ca_dir.empty()) {
        dir = options.ca_dir;
    } else if (!named(options)) {
        dir = find_ca_dir(holds_hashed_certificates);
    }
    if (!dir) {
        return std::nullopt;
    }
    auto ctx = client_context();
    boost::system::error_code ec;
    ctx.add_verify_path(*dir, ec);
    return ec ? std::nullopt : std::optional(std::move(ctx)); // the bundle still answers
}

// Which files the bundle is read from, and how they are: another text once one of them changed.
std::string bundle_files(const std::string& ca_file) {
    const auto source = find_ca_bundle(ca_file, std::getenv, path_exists);
    if (!source) {
        return {};
    }
    std::string out = source->path;
    const auto add = [&out](const std::filesystem::path& path) {
        std::error_code none; // not there: -1 and the earliest time, which is a state as well
        out += std::format("|{}:{}",
                           std::filesystem::last_write_time(path, none).time_since_epoch().count(),
                           std::filesystem::file_size(path, none));
    };
    if (source->kind == CaSource::Kind::file) {
        add(source->path);
    } else {
        for (const auto part : std::views::split(std::string_view(source->path), ':')) {
            add(std::string(part.begin(), part.end()));
        }
    }
    return out;
}

std::expected<ssl::context, Error> make_bundle_context(const std::string& ca_file) {
    auto ctx = client_context();
    boost::system::error_code ec;
    const auto source = find_ca_bundle(ca_file, std::getenv, path_exists);
    if (!source) {
        ctx.set_default_verify_paths(ec);
    } else if (source->kind == CaSource::Kind::file) {
        ctx.load_verify_file(source->path, ec);
    } else {
        for (const auto part : std::views::split(std::string_view(source->path), ':')) {
            const std::string dir(part.begin(), part.end());
            if (!path_exists(dir, true)) { // OpenSSL would trust nothing, and not say why
                ec = make_error_code(boost::system::errc::no_such_file_or_directory);
            } else {
                ctx.add_verify_path(dir, ec);
            }
            if (ec) {
                break;
            }
        }
    }
    if (ec) {
        const bool dirs = source && source->kind == CaSource::Kind::dir;
        return std::unexpected(
            make_error(Code::trust, // kept until one of its files changes
                       std::format("cannot load CA certificates from '{}': {}",
                                   source ? source->path : "OpenSSL defaults",
                                   ec.message()),
                       names_ca(std::getenv)
                           ? std::format("correct {}, or unset it for the system's certificates",
                                         dirs ? "SSL_CERT_DIR" : "SSL_CERT_FILE")
                           : "set SSL_CERT_FILE to a PEM CA bundle"));
    }
    return ctx;
}

// What the settings `read` gives come to. On a thread of its own: see ClientCore::ask_keychain.
std::expected<Keychain, std::string>
sort_out(const std::function<std::expected<std::vector<os::TrustRecord>, std::string>()>& read) {
    std::expected<std::vector<os::TrustRecord>, std::string> records;
    try {
        records = read();
    } catch (const std::exception& e) { // it must not end the process
        records = std::unexpected(std::string(e.what()));
    }
    if (!records) {
        return std::unexpected(std::move(records.error()));
    }
    Keychain out;
    for (const auto& [der, word] : tls_trust(*records)) {
        const auto* at = reinterpret_cast<const unsigned char*>(der.data());
        const std::shared_ptr<X509> cert(d2i_X509(nullptr, &at, static_cast<long>(der.size())),
                                         X509_free);
        if (!cert) {
            continue; // OpenSSL cannot read it, so no chain it checks holds it
        }
        const bool root = X509_self_signed(cert.get(), 0) == 1;
        if (word == TlsTrust::denied) {
            out.denied.push_back(cert);
        } else if (word == (root ? TlsTrust::root : TlsTrust::as_root)) {
            out.trusted.push_back(cert);
        }
    }
    return out;
}

// Whether `chain` (null: none) holds one of `certificates`.
bool holds(const STACK_OF(X509) * chain, const std::vector<std::shared_ptr<X509>>& certificates) {
    for (int i = 0; i < sk_X509_num(chain); ++i) {
        const X509* cert = sk_X509_value(chain, i);
        if (std::ranges::any_of(certificates,
                                [&](const auto& c) { return X509_cmp(c.get(), cert) == 0; })) {
            return true;
        }
    }
    return false;
}

// Whether one of `certificates` signed one of `chain`: a root is seldom sent.
bool signed_by(const STACK_OF(X509) * chain,
               const std::vector<std::shared_ptr<X509>>& certificates) {
    for (int i = 0; i < sk_X509_num(chain); ++i) {
        X509* cert = sk_X509_value(chain, i);
        if (std::ranges::any_of(certificates, [&](const auto& c) {
                return X509_check_issued(c.get(), cert) == X509_V_OK &&
                       X509_verify(cert, X509_get0_pubkey(c.get())) == 1;
            })) {
            return true;
        }
    }
    return false;
}

// Whether a CA that is trusted cures what was found: a date or a name stays wrong with any.
bool lacks_ca(long verify) {
    switch (verify) {
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
    case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
    case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
    case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
    case X509_V_ERR_CERT_UNTRUSTED:
    case X509_V_ERR_CERT_SIGNATURE_FAILURE: // one of that name is trusted, with another key
        return true;
    default:
        return false;
    }
}

Error denied_error(const std::string& host) {
    return make_error(Code::trust,
                      std::format("TLS certificate of {} rejected: a certificate in its chain is "
                                  "set to Never Trust in the keychain",
                                  host),
                      "if it is to be trusted, change that in Keychain Access");
}

// With the bundle: of what goes through a company's proxy, some passes it untouched.
Context make_keychain_context(const ClientOptions& options, const Keychain& keychain) {
    if (keychain.trusted.empty()) {
        return std::nullopt;
    }
    auto ctx = make_bundle_context(options.ca_file);
    if (!ctx) {
        return std::unexpected(std::move(ctx.error()));
    }
    X509_STORE* store = SSL_CTX_get_cert_store(ctx->native_handle());
    for (const auto& cert : keychain.trusted) {
        X509_STORE_add_cert(store, cert.get()); // failed: it is not trusted
    }
    X509_STORE_set_flags(store, X509_V_FLAG_PARTIAL_CHAIN); // a chain may end below a root
    return std::move(*ctx);
}

Context make_context(Roots roots, const ClientOptions& options, const Keychain& keychain) {
    switch (roots) {
    case Roots::directory:
        return make_directory_context(options);
    case Roots::bundle:
        return make_bundle_context(options.ca_file);
    case Roots::keychain:
        break;
    }
    return make_keychain_context(options, keychain);
}

std::string
pool_key(const Url& url, const std::optional<Url>& proxy, const asio::execution_context* owner) {
    return std::format(
        "{}|{}|{}", url.origin(), proxy ? proxy->authority() : "", static_cast<const void*>(owner));
}

} // namespace

namespace {

// Whether the peer of a connection that rested for long is known to be there still.
bool still_there(Connection& conn, std::chrono::nanoseconds now) {
    const auto heard = os::last_heard(conn.tcp().socket().native_handle());
    return heard && *heard <= kHeardLately && !conn.slept(now);
}

} // namespace

// Under `mutex`: moves out every expired idle connection, of any origin, then the oldest
// ones beyond kMaxIdleTotal, so origins visited once don't keep their sockets forever.
void ClientCore::collect_stale(std::vector<std::unique_ptr<Connection>>& out) {
    const auto now = options.since_boot();
    const auto most = std::max(options.pool_idle_most, options.pool_idle_timeout);
    std::size_t total = 0;
    for (auto it = pool.begin(); it != pool.end();) {
        auto& idle = it->second; // oldest first
        while (!idle.empty() && now - idle.front()->idle_since >= most) {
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

std::unique_ptr<Connection> ClientCore::take_idle(const std::string& key, bool again) {
    std::vector<std::unique_ptr<Connection>> stale;
    for (;;) {
        const auto now = options.since_boot();
        bool rested = false; // for longer than any request may trust without a look
        bool closing = false;
        std::unique_ptr<Connection> conn;
        {
            const std::scoped_lock lock(mutex);
            collect_stale(stale);
            const auto it = pool.find(key);
            if (it != pool.end()) {
                auto& latest = it->second.back(); // most recently used first
                const auto idle = now - latest->idle_since;
                rested = idle >= options.pool_idle_timeout;
                closing = idle >= latest->kept_for - kBeforeItCloses;
                if (again || !rested) {
                    conn = std::move(latest);
                    it->second.pop_back();
                    if (it->second.empty()) {
                        pool.erase(it);
                    }
                }
            }
        }
        discard(stale);
        // The liveness probes are syscalls: made outside the lock.
        if (!conn ||
            (!closing && (!rested || still_there(*conn, now)) &&
             idle_socket_alive(conn->tcp().socket(), conn->unused && conn->tls() != nullptr))) {
            return conn;
        }
        stale.push_back(std::move(conn));
        discard(stale);
    }
}

void ClientCore::remember_session(Connection& conn) {
    TlsStream* tls = conn.tls();
    // A resumed session shows no chain: one is kept only when its chain was looked at, and is fine.
    if (tls == nullptr || denies(conn).value_or(true)) {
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
    if (!still_trusted(conn)) {
        return;
    }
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
    conn->rest(options.since_boot());
    keep(std::move(conn));
}

void ClientCore::keep(std::unique_ptr<Connection> conn) {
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
        if (still_trusted(*conn)) {
            auto& idle = pool[conn->key];
            idle.push_back(std::move(conn));
            if (idle.size() > options.max_idle_per_host) {
                stale.push_back(std::move(idle.front()));
                idle.pop_front();
            }
        } else {
            stale.push_back(std::move(conn));
        }
        collect_stale(stale);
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

// Waits for `call`, at most `timeout`, asking again after lookup_pause(). nullopt: it has not
// answered in that time, or the caller was cancelled; it is left to finish on its own thread.
template <typename T>
asio::awaitable<std::optional<std::expected<T, std::string>>>
await_answer(std::shared_ptr<Answer<T>> call, std::chrono::milliseconds timeout) {
    using std::chrono::milliseconds;
    const auto started = Clock::now();
    const auto deadline = started + timeout;
    asio::steady_timer tick(co_await asio::this_coro::executor);
    for (;;) {
        std::optional<std::expected<T, std::string>> result;
        {
            const std::scoped_lock lock(call->mutex);
            result = call->result;
        }
        const auto now = Clock::now();
        if (result || now >= deadline) {
            co_return result;
        }
        const auto waited = std::chrono::duration_cast<milliseconds>(now - started);
        tick.expires_at(std::min(now + detail::lookup_pause(waited), deadline));
        (void)co_await tick.async_wait(kTuple);
        if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
            co_return std::nullopt;
        }
    }
}

asio::awaitable<std::expected<Endpoints, Error>>
await_lookup(std::shared_ptr<Lookup> lookup, std::string host, std::chrono::milliseconds timeout) {
    auto result = co_await await_answer(std::move(lookup), timeout);
    if (!result) {
        if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
            co_return std::unexpected(make_error(Code::cancelled, "DNS lookup cancelled"));
        }
        co_return std::unexpected(
            make_error(Code::timeout,
                       std::format("cannot resolve '{}': no answer in {}", host, timeout),
                       "check this machine's DNS"));
    }
    if (!*result) {
        co_return std::unexpected(
            make_error(Code::resolve,
                       std::format("cannot resolve '{}': {}", host, result->error()),
                       "check the host's name in the url, and this machine's DNS"));
    }
    co_return std::move(**result);
}

} // namespace

namespace {

std::string name_key(const std::string& host, std::uint16_t port) {
    return std::format("{}:{}", host, port);
}

} // namespace

asio::awaitable<std::expected<std::vector<tcp::endpoint>, Error>>
ClientCore::resolve(const std::string& host, std::uint16_t port) {
    // An address (a router on this machine or the LAN) is its own answer: no thread, no wait.
    boost::system::error_code not_address;
    if (const auto address = asio::ip::make_address(host, not_address); !not_address) {
        co_return Endpoints{tcp::endpoint{address, port}};
    }
    const std::string key = name_key(host, port);
    const auto now = options.since_boot();
    std::shared_ptr<Lookup> lookup;
    bool start = false;
    {
        const std::scoped_lock lock(dns->mutex);
        if (auto hit = dns->cached(key, now)) {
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
                               "check this machine's DNS"));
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
                         expires = now + options.dns_ttl] {
                const LookupPermit permit; // taken in resolve(), returned when the lookup ends
                auto answer =
                    lookup_blocking(resolver, host, port).transform(detail::interleave_families);
                const std::scoped_lock lock(state->mutex);
                if (answer && !answer->empty()) {
                    state->store(key, *answer, expires); // cached before it leaves `running`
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
ClientCore::tunnel(Connection& conn, const Url& url, const Url& proxy) const {
    const std::string authority = url.authority();
    std::string head = std::format(
        "CONNECT {0} HTTP/1.1\r\nHost: {0}\r\nUser-Agent: {1}\r\n", authority, options.user_agent);
    if (!proxy.userinfo.empty()) {
        head += std::format("Proxy-Authorization: Basic {}\r\n", base64(proxy.userinfo));
    }
    head += "\r\n";
    if (const auto ec = co_await write_all(conn, head, {}, options.connect_timeout); ec) {
        co_return std::unexpected(to_error(ec, "proxy CONNECT", Code::proxy));
    }
    Parser parser;
    parser.header_limit(static_cast<std::uint32_t>(kHeaderLimit));
    parser.skip(true); // a CONNECT 2xx has no body: the tunnel starts right after the head
    conn.expires_after(options.connect_timeout); // for the whole answer
    while (!parser.is_header_done()) {
        if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
            co_return std::unexpected(make_error(Code::cancelled, "proxy CONNECT: cancelled"));
        }
        auto awaited = co_await read_raw(conn, kHeadRead);
        auto& [ec, n] = awaited;
        if (!ec) {
            conn.buffer.consume(parser.put(conn.buffer.data(), ec));
            if (ec == http::error::need_more) {
                ec = {};
            }
        }
        if (ec) {
            co_return std::unexpected(to_error(ec, "proxy CONNECT", Code::proxy));
        }
    }
    const unsigned status = parser.get().result_int();
    if (status / 100 != 2) {
        co_return std::unexpected(make_error(
            Code::proxy,
            std::format("proxy {} answered {} to CONNECT {}", proxy.authority(), status, authority),
            status == 407 ? "put credentials in the proxy URL: http://user:pass@host:port" : ""));
    }
    if (conn.buffer.size() != 0) {
        co_return std::unexpected(
            make_error(Code::proxy, "proxy sent bytes before the TLS handshake"));
    }
    co_return std::expected<void, Error>{};
}

// On a thread of its own: it asks a service of the system, which may hang, and neither this thread
// nor the client's end waits for that.
std::shared_ptr<Answer<Keychain>> ClientCore::ask_keychain() {
    std::shared_ptr<Answer<Keychain>> answer;
    {
        const std::scoped_lock lock(mutex);
        if (keychain) {
            return keychain;
        }
        answer = keychain = std::make_shared<Answer<Keychain>>();
        keychain_until = Clock::now() + options.trust_wait;
    }
    try {
        std::thread([answer, read = options.trust_records] {
            auto sorted = sort_out(read);
            const std::scoped_lock lock(answer->mutex);
            answer->result = std::move(sorted);
        }).detach();
    } catch (const std::exception& e) { // no thread to be had
        const std::scoped_lock lock(answer->mutex);
        answer->result = std::unexpected(std::string(e.what()));
    }
    return answer;
}

std::optional<bool> ClientCore::denies(Connection& conn) {
    TlsStream* tls = conn.tls();
    if (conn.seen || !options.trust_records || tls == nullptr) {
        return false;
    }
    const auto answer = ask_keychain();
    std::string unread;
    {
        const std::scoped_lock lock(answer->mutex);
        const auto& result = answer->result;
        if (!result) {
            return std::nullopt;
        }
        if (*result) {
            const auto& denied = (*result)->denied;
            SSL* native = tls->native_handle();
            if (holds(SSL_get_peer_cert_chain(native), denied) ||
                holds(SSL_get0_verified_chain(native), denied)) {
                return true;
            }
        } else {
            unread = result->error();
        }
    }
    if (!unread.empty()) {
        warn_once(unread);
    }
    conn.seen = true; // also unread: there will be no other answer
    return false;
}

asio::awaitable<std::expected<void, Error>> ClientCore::look_at(Connection& conn) {
    auto denied = denies(conn);
    if (!denied) {
        const auto left =
            std::chrono::ceil<std::chrono::milliseconds>(keychain_until - Clock::now());
        (void)co_await await_answer(ask_keychain(), left);
        if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
            co_return std::unexpected(make_error(Code::cancelled, "TLS handshake cancelled"));
        }
        denied = denies(conn);
    }
    if (!denied) {
        warn_once(std::format("no answer in {}", options.trust_wait));
    } else if (*denied) {
        co_return std::unexpected(denied_error(conn.host));
    }
    co_return std::expected<void, Error>{};
}

bool ClientCore::denies(const Chain& refused) {
    if (!options.trust_records) {
        return false;
    }
    const auto answer = ask_keychain();
    const std::scoped_lock lock(answer->mutex);
    const auto& result = answer->result;
    if (!result || !*result) {
        return false;
    }
    const auto& denied = (*result)->denied;
    return holds(refused.get(), denied) || signed_by(refused.get(), denied);
}

void ClientCore::warn_once(const std::string& why) {
    {
        const std::scoped_lock lock(mutex);
        if (std::exchange(warned, true)) {
            return;
        }
    }
    if (options.denials_unseen) {
        options.denials_unseen(why);
    }
}

asio::awaitable<std::expected<std::shared_ptr<ssl::context>, Error>>
ClientCore::trust(Roots roots) {
    const auto stored =
        [](const Made& made) -> std::expected<std::shared_ptr<ssl::context>, Error> {
        auto& context = *made.context;
        if (!context) {
            return std::unexpected(context.error());
        }
        return *context ? std::shared_ptr<ssl::context>(made.context, &**context) : nullptr;
    };
    const auto files_now = [&] {
        return roots == Roots::directory ? std::string{} : bundle_files(options.ca_file);
    };
    auto& made = contexts[std::to_underlying(roots)];
    std::optional<Keychain> adds;
    for (int loads = 0; loads < kMaxLoads; ++loads) {
        const auto files = files_now();
        {
            const std::scoped_lock lock(mutex);
            if (made.context && made.files == files) {
                co_return stored(made);
            }
        }
        if (!adds && roots == Roots::keychain && options.trust_records) {
            auto answer = co_await await_answer(ask_keychain(), options.connect_timeout);
            if (!answer) {
                if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
                    co_return std::unexpected(
                        make_error(Code::cancelled, "TLS handshake cancelled"));
                }
                answer = std::unexpected(std::format("no answer in {}", options.connect_timeout));
            }
            if (!*answer) {
                co_return std::unexpected(make_error(
                    Code::tls,
                    std::format("what the keychain trusts cannot be read: {}", answer->error()),
                    "set SSL_CERT_FILE to the CA that signed it"));
            }
            adds = std::move(**answer);
        }
        // Reading files and parsing them holds up nobody else either. Two that ask at once may both
        // build it: the first one stored stays.
        auto context = make_context(roots, options, adds.value_or(Keychain{}));
        std::vector<std::unique_ptr<Connection>> stale;
        std::expected<std::shared_ptr<ssl::context>, Error> out;
        {
            const std::scoped_lock lock(mutex);
            if (files_now() != files) {
                continue; // changed since: this may be what another load has replaced already
            }
            if (!made.context || made.files != files) {
                // One that cannot be read now, half written perhaps, takes no trust away.
                if (context || !made.context || !*made.context) {
                    if (made.context) {
                        ++trust_age;
                        sessions.clear();
                        for (auto& [key, idle] : pool) {
                            std::ranges::move(idle, std::back_inserter(stale));
                        }
                        pool.clear();
                    }
                    made.context = std::make_shared<Context>(std::move(context));
                }
                made.files = files;
            }
            out = stored(made);
        }
        discard(stale);
        co_return out;
    }
    co_return std::unexpected(
        make_error(Code::tls, "the CA certificates changed each time they were read"));
}

// `refused` is the server's chain when `trusted` does not vouch for it. Another set may: that takes
// a new connection.
asio::awaitable<std::expected<void, Error>> ClientCore::handshake(
    Connection& conn, const Url& url, std::shared_ptr<ssl::context> trusted, Chain& refused) {
    conn.start_tls(std::move(trusted));
    TlsStream& tls = *conn.tls();
    SSL* native = tls.native_handle();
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
        // Read again since it was handed out: then it is none of this age.
        const bool current = std::ranges::any_of(contexts, [&conn](const Made& made) {
            return made.context && *made.context && **made.context &&
                   &***made.context == conn.trusted.get();
        });
        conn.trust_age = current ? trust_age : trust_age - 1;
        if (auto it = sessions.find(url.host); current && it != sessions.end()) {
            // A copy of its own: a handshake writes to the session it resumes, and other
            // connections may be resuming this one on other threads.
            if (const SessionPtr own(SSL_SESSION_dup(it->second.get())); own) {
                SSL_set_session(native, own.get());
            }
        }
    }
    conn.expires_after(options.connect_timeout);
    auto awaited = co_await tls.async_handshake(ssl::stream_base::client, kTuple);
    auto& [ec] = awaited;
    conn.finished();
    if (ec) {
        if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
            co_return std::unexpected(make_error(Code::cancelled, "TLS handshake cancelled"));
        }
        if (const long verify = SSL_get_verify_result(native); verify != X509_V_OK) {
            refused.reset(X509_chain_up_ref(SSL_get_peer_cert_chain(native)));
            const std::string_view or_else = options.trust_records ? os::kOrTrustTheCa : "";
            co_return std::unexpected(make_error(
                Code::tls,
                std::format("TLS certificate of {} rejected: {}",
                            url.host,
                            X509_verify_cert_error_string(verify)),
                lacks_ca(verify)
                    ? std::format("set SSL_CERT_FILE to the CA that signed it{}", or_else)
                    : std::string{}));
        }
        co_return std::unexpected(
            to_error(ec, std::format("TLS handshake with {}", url.host), Code::tls));
    }
    ++tls_handshakes;
    if (SSL_session_reused(native) != 0) {
        ++tls_resumed;
    }
    co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::unique_ptr<Connection>, Error>>
ClientCore::connect(const Url& url,
                    const std::optional<Url>& proxy,
                    std::string key,
                    asio::execution_context* owner) {
    std::expected<std::unique_ptr<Connection>, Error> conn;
    Chain refused; // null: it was not
    if (!url.tls) {
        conn = co_await connect_once(url, proxy, std::move(key), owner, nullptr, refused);
        co_return conn;
    }
    if (options.trust_records) {
        ask_keychain(); // beside the handshake, so that its answer costs no time
    }
    auto order = kRoots;
    {
        const std::scoped_lock lock(mutex);
        std::ranges::stable_partition(order, [&](Roots roots) { return roots == vouched; });
    }
    for (const Roots roots : order) {
        const auto context = co_await trust(roots);
        if (!context) {
            Error why = context.error();
            if (refused && why.code != Code::cancelled) {
                why.message = std::format("{}; {}", conn.error().message, why.message);
                why.code = conn.error().code; // of this server; the sets asked serve others
            }
            co_return std::unexpected(std::move(why));
        }
        if (*context == nullptr) {
            continue;
        }
        refused.reset();
        conn = co_await connect_once(url, proxy, key, owner, *context, refused);
        if (conn) {
            const std::scoped_lock lock(mutex);
            vouched = roots;
        }
        if (!refused) {
            co_return conn;
        }
    }
    if (denies(refused)) {
        co_return std::unexpected(denied_error(url.host));
    }
    co_return conn;
}

asio::awaitable<std::expected<std::unique_ptr<Connection>, Error>>
ClientCore::connect_once(const Url& url,
                         const std::optional<Url>& proxy,
                         std::string key,
                         asio::execution_context* owner,
                         std::shared_ptr<ssl::context> trusted,
                         Chain& refused) {
    const Url& hop = proxy ? *proxy : url;
    auto endpoints = co_await resolve(hop.host, hop.port);
    if (!endpoints) {
        co_return std::unexpected(std::move(endpoints.error()));
    }
    auto socket = co_await detail::dial(
        std::move(*endpoints), options.happy_eyeballs_delay, options.connect_timeout);
    if (!socket) {
        if (socket.error().code != Code::cancelled) {
            dns->forget(name_key(hop.host, hop.port));
        }
        if (proxy && socket.error().code == Code::connect) {
            socket.error().code = Code::proxy;
            socket.error().fix = "check HTTPS_PROXY / HTTP_PROXY";
        }
        co_return std::unexpected(std::move(socket.error()));
    }
    ++connects;
    boost::system::error_code ignored; // a peer gone already: the next write says so
    dns->answered(name_key(hop.host, hop.port), socket->remote_endpoint(ignored));
    tune_socket(*socket);
    auto conn = std::make_unique<Connection>(std::move(key), url.host, owner, std::move(*socket));
    if (url.tls) {
        if (proxy) {
            if (auto ok = co_await tunnel(*conn, url, *proxy); !ok) {
                co_return std::unexpected(std::move(ok.error()));
            }
        }
        if (auto ok = co_await handshake(*conn, url, std::move(trusted), refused); !ok) {
            co_return std::unexpected(std::move(ok.error()));
        }
    }
    co_return conn;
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
        if (!error && !conn->unfit && parser->is_done() && parser->keep_alive() &&
            conn->buffer.size() == 0 &&
            parser->get().result() != http::status::switching_protocols) {
            if (const auto kept = keep_alive_of(parser->get()[http::field::keep_alive])) {
                conn->kept_for = *kept;
            }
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
    bool head_request;
    std::unique_ptr<Parser> parser;
    std::vector<Header> headers;
    std::string url;
    std::chrono::milliseconds idle_timeout{};
    std::chrono::milliseconds first_byte_timeout{}; // until the body's first byte
    bool close_ends_body = false;                   // Request::close_ends_body
    bool maybe_cut = false;                         // Stream::maybe_cut()
    bool body_started = false;
    std::optional<Clock::time_point> end_by{}; // no read waits past it
    bool sent = false;                // the whole request was written: Error::sent of every failure
    bool credentials_dropped = false; // Response::credentials_dropped
    std::optional<Error> error;       // set once; every later read() returns it

    // Records the failure, closes the socket now (cancellation = close), returns the error.
    const Error& fail(Error why) {
        error = std::move(why);
        error->sent = sent;
        if (conn) {
            conn->close();
        }
        return *error;
    }

    // An error's body is not waited for as a reply is: one that comes a byte at a time has an end.
    void hurry() {
        end_by = Clock::now() + std::min(idle_timeout, client->options.error_body_wait);
    }

    // After the last piece the reader wanted: takes in the end of the body, so that the destructor
    // can pool the connection. Whatever comes instead of it closes the connection.
    asio::awaitable<void> read_end(Stream& self) {
        if (!parser->keep_alive() || !client->ends_bodies(conn->key)) {
            co_return;
        }
        end_by = Clock::now() + client->options.end_wait;
        while (true) {
            const auto rest = co_await self.read();
            if (!rest || rest->empty()) {
                break;
            }
        }
        if (error && error->code == Code::timeout) {
            client->never_ends(conn->key);
        }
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

bool Stream::has_body() const noexcept {
    const unsigned code = status();
    return !impl_->head_request && code / 100 != 1 && code != 204 && code != 304;
}

const std::string& Stream::url() const noexcept {
    return impl_->url;
}

std::optional<std::uint64_t> Stream::content_length() const noexcept {
    const auto length = impl_->parser->content_length();
    return length ? std::optional<std::uint64_t>(*length) : std::nullopt;
}

bool Stream::maybe_cut() const noexcept {
    return impl_->maybe_cut;
}

asio::awaitable<std::expected<std::span<const char>, Error>> Stream::read() {
    Impl& s = *impl_;
    if (s.error) {
        co_return std::unexpected(*s.error);
    }
    if (!s.conn->body) {
        s.conn->body = std::make_unique_for_overwrite<std::array<char, kReadBuffer>>();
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
                const Error& failed = s.fail(to_error(ec, "reading response body", Code::closed));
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
        auto wait = s.body_started ? s.idle_timeout : s.first_byte_timeout;
        if (s.end_by) {
            wait = std::chrono::ceil<std::chrono::milliseconds>(*s.end_by - Clock::now());
            if (wait <= std::chrono::milliseconds::zero()) {
                co_return std::unexpected(
                    s.fail(make_error(Code::timeout, "the response body does not end")));
            }
        }
        s.conn->expires_after(wait);
        auto awaited = co_await read_raw(*s.conn, kReadBuffer);
        auto& [ec, n] = awaited;
        if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
            co_return std::unexpected(
                s.fail(make_error(Code::cancelled, "response read cancelled")));
        }
        const bool unsaid = s.close_ends_body && ec == ssl::error::stream_truncated;
        if ((ec == asio::error::eof || unsaid) && n == 0) {
            s.parser->put_eof(ec); // ends a close-delimited body; anything else is cut short
            s.maybe_cut = unsaid;
        }
        if (ec) {
            co_return std::unexpected(s.fail(to_error(ec, "reading response body", Code::closed)));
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
    auto head =
        head_of(request,
                absolute_form ? std::format("{}{}", url.origin(), url.target) : url.target,
                host_header(url),
                options.user_agent,
                absolute_form && !via->userinfo.empty() ? "Basic " + base64(via->userinfo) : "");
    if (!head) {
        co_return std::unexpected(std::move(head.error()));
    }
    // Head and body start go out in one write; the rest of the body is sent from where it lies.
    std::string& first = *head;
    const std::string_view body = request.body;
    const std::size_t joined =
        std::min(body.size(), kFirstWrite - std::min(kFirstWrite, first.size()));
    first.append(body.substr(0, joined));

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
    bool sent = false; // in either attempt
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto conn = attempt == 0 ? take_idle(key, replayable) : nullptr;
        const bool was_reused = conn != nullptr;
        if (was_reused) {
            ++reused;
            conn->unused = false;
        } else {
            auto fresh = co_await connect(url, via, key, owner);
            if (!fresh) {
                fresh.error().sent = sent;
                co_return std::unexpected(std::move(fresh.error()));
            }
            conn = std::move(*fresh);
        }
        if (options.trust_records) {
            auto fine = co_await look_at(*conn);
            if (!fine) { // final: another set of certificates does not make up for it
                fine.error().sent = sent;
                conn->close();
                co_return std::unexpected(std::move(fine.error()));
            }
        }
        auto impl =
            std::make_unique<Stream::Impl>(self, std::move(conn), request.method == Method::head);
        impl->url = std::format("{}{}", url.origin(), url.target);
        impl->idle_timeout = request.idle_timeout;
        impl->first_byte_timeout = std::max(request.idle_timeout, request.first_byte_timeout);
        impl->close_ends_body = request.close_ends_body;
        Connection& c = *impl->conn;
        auto ec = co_await write_all(c, first, body.substr(joined), request.idle_timeout);
        sent = sent || !ec;
        impl->sent = sent;
        if (ec == asio::error::broken_pipe || ec == asio::error::connection_reset) {
            // A server may refuse a request before it took it whole (a 413, a 401) and close. What
            // it said is in the socket: the next read brings it, or the end.
            c.unfit = true;
            ec = {};
        }
        bool answered = false; // any response byte arrived: a replay could duplicate the request
        unsigned interim = 0;
        // The head, read in raw pieces and fed to the parser, so the idle timeout restarts
        // whenever bytes arrive (Beast's own reads wait for the whole head under one
        // deadline). Interim responses (100 Continue, 103 Early Hints) are skipped.
        while (!ec) {
            Parser& parser = *impl->parser;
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
            if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
                break;
            }
            c.expires_after(answered ? request.idle_timeout : impl->first_byte_timeout);
            const auto awaited = co_await read_raw(c, kHeadRead);
            const auto& [rec, rn] = awaited;
            answered = answered || rn > 0;
            ec = rec;
        }
        if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
            co_return std::unexpected(impl->fail(make_error(Code::cancelled, "request cancelled")));
        }
        if (ec) {
            // Origin and path only: the query may carry an API key.
            const Error& failed = impl->fail(to_error(
                ec,
                std::format(
                    "{} {}{}", name_of(request.method), url.origin(), without_query(url.target)),
                Code::closed));
            if (replayable && was_reused && !answered && failed.code == Code::closed) {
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

namespace {

// How a body is packed, by every such line of its headers (a second one names one more layer).
// `ours`: whether unpacking it is this client's work; it is the caller's own when it named the
// codings it takes.
std::expected<Coding, Error> body_coding(std::span<const Header> headers, bool ours) {
    std::string codings;
    for (const auto& h : headers) {
        if (ours && iequals(h.name, "content-encoding")) {
            codings.append(codings.empty() ? "" : ", ").append(h.value);
        }
    }
    return coding_of(codings);
}

Error over(std::size_t limit) {
    return make_error(Code::too_large, std::format("response body over {} bytes", limit));
}

Error after_sending(Error why) {
    why.sent = true;
    return why;
}

} // namespace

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
    bool credentials_dropped = false;
    // Every error from the first redirect on: a server had the whole request and answered it.
    const auto failed = [](Error why) { return std::unexpected(after_sending(std::move(why))); };
    for (unsigned redirects = 0;; ++redirects) {
        auto stream = co_await or_cancelled(impl_->open_once(impl_, *url, request));
        if (!stream) {
            if (redirects > 0) {
                co_return failed(std::move(stream.error()));
            }
            co_return stream;
        }
        stream->impl_->credentials_dropped = credentials_dropped;
        const unsigned status = stream->status();
        const bool redirect =
            status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        const auto field = stream->impl_->parser->get()[http::field::location];
        const std::string_view location(field.data(), field.size());
        if (!request.follow_redirects || !redirect || location.empty()) {
            co_return stream;
        }
        if (redirects == impl_->options.max_redirects) {
            co_return failed(
                make_error(Code::too_many_redirects,
                           std::format("more than {} redirects", impl_->options.max_redirects)));
        }
        auto next_text = resolve_url(stream->url(), location);
        if (!next_text) {
            co_return failed(std::move(next_text.error()));
        }
        auto next = parse_url(*next_text);
        if (!next) {
            co_return failed(std::move(next.error()));
        }
        const bool cross_origin = next->origin() != url->origin();
        // A body is never sent to an origin it wasn't meant for, whatever the method.
        if (cross_origin && (original != Method::get || !request.body.empty())) {
            co_return failed(make_error(
                Code::redirect_refused,
                std::format("refused to follow a redirect of a request with a method other than "
                            "GET or with a body from {} to {}",
                            url->origin(),
                            next->origin()),
                "use the final address as the url"));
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
            credentials_dropped = true;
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

asio::awaitable<std::expected<bool, Error>> HttpsClient::warm(std::string url_text) {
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
    if (auto idle = impl_->take_idle(key, true)) {
        impl_->keep(std::move(idle));
        co_return false;
    }
    auto conn = co_await or_cancelled(impl_->connect(*url, *proxy, std::move(key), owner));
    if (!conn) {
        co_return std::unexpected(std::move(conn.error()));
    }
    if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
        (*conn)->close();
        co_return std::unexpected(make_error(Code::cancelled, "pre-warm cancelled"));
    }
    if (!(*conn)->unfit) {
        (*conn)->unused = true;
        impl_->release(std::move(*conn));
    }
    co_return true;
}

asio::awaitable<std::expected<Response, Error>> HttpsClient::request(Request request) {
    // A whole body is asked for compressed: a model list is a tenth of its size on the wire. A
    // caller that names its own codings gets the bytes as they came.
    const bool unpack = !find_header(request.headers, "accept-encoding");
    if (unpack) {
        request.headers.push_back({.name = "Accept-Encoding", .value = "gzip"});
    }
    const std::size_t limit = impl_->options.max_body;
    std::string body;
    bool full = false; // more came than fits, unpacked
    const auto collect = [&](std::span<const char> piece) {
        full = piece.size() > limit - body.size();
        if (full) {
            return Next::stop;
        }
        body.append(piece.data(), piece.size());
        return Next::more;
    };
    auto response = co_await exchange(std::move(request), unpack, limit, collect);
    if (full) {
        co_return std::unexpected(after_sending(over(limit)));
    }
    if (response && !body.empty()) {
        response->body = std::move(body);
    }
    co_return response;
}

asio::awaitable<std::expected<Response, Error>> HttpsClient::stream(Request request,
                                                                    OnChunk on_chunk) {
    // Nobody asks for a packed stream: a gateway may still pass its upstream's on as it came.
    const bool unpack = !find_header(request.headers, "accept-encoding");
    constexpr auto kUnbounded = std::numeric_limits<std::size_t>::max();
    return exchange(std::move(request), unpack, kUnbounded, std::move(on_chunk));
}

asio::awaitable<std::expected<Response, Error>>
HttpsClient::exchange(Request request, bool unpack, std::size_t most, OnChunk on_chunk) {
    auto stream = co_await open(std::move(request));
    if (!stream) {
        co_return std::unexpected(std::move(stream.error()));
    }
    Response response{.status = stream->status(),
                      .headers = stream->headers(),
                      .body = {},
                      .url = stream->url(),
                      .credentials_dropped = stream->impl_->credentials_dropped};
    // Of an error the status is the answer: whatever goes wrong with the body, which only says why,
    // what came of it is enough.
    const bool success = response.status / 100 == 2;
    if (!success) {
        stream->impl_->hurry();
    }
    // A HEAD's headers say what a GET would bring, and stay.
    const auto coding = body_coding(response.headers, unpack && stream->has_body());
    if (!coding && success) {
        co_return std::unexpected(after_sending(coding.error()));
    }
    std::unique_ptr<BodyDecoder> decoder; // most bodies need none
    if (coding && *coding != Coding::identity) {
        decoder = std::make_unique<BodyDecoder>(*coding);
        // They describe the bytes on the wire, not those handed on.
        std::erase_if(response.headers, [](const Header& h) {
            return iequals(h.name, "content-encoding") || iequals(h.name, "content-length");
        });
    }
    std::string plain;
    std::size_t wire = 0;
    for (bool ended = false; !ended;) {
        const auto chunk = co_await stream->read();
        if (!chunk) {
            if (success || chunk.error().code == Code::cancelled) {
                co_return std::unexpected(chunk.error());
            }
            break;
        }
        ended = chunk->empty();
        std::span<const char> piece = *chunk;
        wire += piece.size();
        if (success && wire > most) {
            co_return std::unexpected(after_sending(over(most)));
        }
        if (decoder) {
            plain.clear();
            const auto limit = impl_->options.max_body;
            if (auto ok = ended ? decoder->finish(plain, limit)
                                : decoder->write({piece.data(), piece.size()}, plain, limit);
                !ok) {
                if (success) {
                    co_return std::unexpected(after_sending(std::move(ok.error())));
                }
                ended = true;
            }
            piece = plain;
        }
        if (piece.empty()) {
            continue;
        }
        if (success) {
            const auto next = on_chunk(piece);
            // on_chunk may cancel this coroutine (the user pressed Esc): report it as an
            // error now, before awaiting again would throw.
            if (is_cancelled(co_await asio::this_coro::cancellation_state)) {
                co_return std::unexpected(
                    after_sending(make_error(Code::cancelled, "stream cancelled")));
            }
            if (next == Next::done) {
                co_await stream->impl_->read_end(*stream);
                break;
            }
            if (next == Next::stop) {
                break; // stream dies unread: its connection closes
            }
        } else {
            const auto room = kErrorBodyLimit - response.body.size();
            response.body.append(piece.data(), std::min(room, piece.size()));
            if (response.body.size() == kErrorBodyLimit) {
                break; // enough to explain the error; the unread rest closes the connection
            }
        }
    }
    co_return response;
}

} // namespace lol::net
