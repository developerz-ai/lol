#pragma once

#include "lol/net/error.hpp"
#include "lol/net/proxy.hpp"
#include "lol/os/trust.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::net {

enum class Method : std::uint8_t { get, head, post, put, patch, delete_ };

struct Header {
    std::string name;
    std::string value;
};

// A blocking host lookup: the host's addresses as text ("127.0.0.1", "::1"), or why not.
// Runs on a thread of its own, which the client never waits for.
using HostResolver = std::function<std::expected<std::vector<std::string>, std::string>(
    const std::string& host, std::uint16_t port)>;

// The `{}` initializers below look redundant to clang-tidy, but without them GCC's
// -Wmissing-field-initializers (an error under -Werror) fires on every designated
// initializer that leaves a field out, which is how these option structs are meant to be used.
// NOLINTBEGIN(readability-redundant-member-init)
struct Request {
    Method method = Method::get;
    std::string url;
    // Replace same-named defaults (User-Agent, Host). Content-Length and Transfer-Encoding are
    // the client's: it frames the body.
    std::vector<Header> headers{};
    std::string body{};
    // No bytes for this long = Code::timeout. Reset on every read and write, so a long
    // generation or a slow upload is fine and a silently dead stream is not.
    std::chrono::milliseconds idle_timeout{std::chrono::seconds{120}};
    // The wait for the first byte of the body, when longer than idle_timeout: a model call, whose
    // first byte comes after a local model loads, a long think, or a gateway's walk over its
    // accounts (5 min each). 0 = idle_timeout.
    std::chrono::milliseconds first_byte_timeout{0};
    bool follow_redirects = true;
    // A POST/PATCH that a reused pooled connection drops before any response byte is sent once
    // more on a fresh connection. Off by default: the server may have acted on it. A model call
    // turns it on: the server never answered, and a stale keep-alive is the usual cause.
    bool replay_unanswered = false;
    // A server that closes a TLS connection without a word (no close_notify) has ended a body that
    // says neither its length nor its chunks, as browsers take it: for a page to read, and for who
    // asks Stream::maybe_cut() what else it is. Off by default: anybody on the way can cut a
    // connection, and half a reply or half a download must not pass for a whole one.
    bool close_ends_body = false;
};

// Case-insensitive header lookup; the first match.
[[nodiscard]] std::optional<std::string_view> find_header(std::span<const Header> headers,
                                                          std::string_view name);

struct Response {
    unsigned status = 0;
    std::vector<Header> headers{};
    std::string body{};
    std::string url{}; // the final URL, after redirects
    // A redirect left the first origin: of the request's headers only those known to carry no
    // credential went any further, back to that origin included.
    bool credentials_dropped = false;

    [[nodiscard]] std::optional<std::string_view> header(std::string_view name) const {
        return find_header(headers, name);
    }
};

// What the reader of a streamed body says to each piece of it.
enum class Next : std::uint8_t {
    more, // go on
    done, // the message in it is whole: the body has only its own end left, and the connection can
          // serve again after it
    stop, // enough, or wrong: close now, so that the server stops sending (and billing)
};

using OnChunk = std::function<Next(std::span<const char>)>;

struct ClientOptions {
    ProxyConfig proxy{};   // default: direct; the app passes ProxyConfig::from_env(std::getenv)
    std::string ca_file{}; // a PEM bundle; empty = probe (find_ca_bundle)
    // Certificates named by subject hash, asked before the bundle: a server is refused only when
    // neither vouches for it. Empty = probe (find_ca_dir), unless ca_file or the
    // environment names what to trust.
    std::string ca_dir{};
    // What this machine's user and administrator said about trust: asked once, beside the first TLS
    // connection, and never when ca_file or the environment names what to trust. What they trust is
    // added after a server was refused; a chain with a certificate they deny is refused whoever
    // vouches for it. Like the resolver it runs on a thread of its own, which the client never
    // waits for. Empty = the system's (os::kTrustReader), where it has any; tests pass a fake.
    std::function<std::expected<std::vector<os::TrustRecord>, std::string>()> trust_records{};
    // How long after that question a request to a server that is vouched for waits for the answer:
    // only with it does lol know what is denied. Apple's own call takes the service for hung after
    // 5 s. Without an answer the request goes out, and the connection is looked at once it comes.
    std::chrono::milliseconds trust_wait{std::chrono::seconds{5}};
    // Told once, for the log, why what the keychain denies goes unseen. On the thread of a request.
    std::function<void(const std::string& why)> denials_unseen{};
    std::string user_agent{}; // empty = "lol/<version>"
    HostResolver resolver{};  // empty = the system's getaddrinfo; tests pass a fake
    // The time since boot, sleep included: idle connections and looked-up addresses age by it.
    // Empty = the kernel's; tests pass a fake.
    std::function<std::chrono::nanoseconds()> since_boot{};
    std::size_t max_idle_per_host = 8;
    // How long a connection may have been idle for a request that is never sent twice: below the
    // keep-alive of common servers (25 s and more), as one closed in the moment it is written to
    // would lose the request. Less when the server says so (`Keep-Alive: timeout=5`).
    std::chrono::milliseconds pool_idle_timeout{std::chrono::seconds{20}};
    // Any other request gets one idle for as long as this, if the peer answered the kernel's last
    // question (os::last_heard) and the machine did not sleep since. Most model APIs keep an idle
    // connection for 200 to 400 s; a new one costs three round trips where this costs one.
    std::chrono::milliseconds pool_idle_most{std::chrono::minutes{4}};
    // After Next::done the end of the body may be a packet away (OpenRouter: 0.1 to 1.6 ms after
    // `data: [DONE]`), and a new connection costs two round trips or more. An origin that lets the
    // wait run out once is not waited for again by this client.
    std::chrono::milliseconds end_wait{50};
    // How long the body of an error reply is waited for, in all: the status is the answer, the
    // body only its reason.
    std::chrono::milliseconds error_body_wait{std::chrono::seconds{10}};
    std::chrono::milliseconds dns_ttl{std::chrono::seconds{60}};
    std::chrono::milliseconds connect_timeout{std::chrono::seconds{30}};
    std::chrono::milliseconds happy_eyeballs_delay{250};
    std::size_t max_body = std::size_t{64} << 20U; // request() only; streams are unbounded
    unsigned max_redirects = 5;
};

// NOLINTEND(readability-redundant-member-init)

// Counters since construction, for tests, `bench/` and the debug log.
struct ClientStats {
    std::uint64_t dns_lookups = 0;
    std::uint64_t dns_hits = 0;
    std::uint64_t connects = 0;
    std::uint64_t reused = 0;
    std::uint64_t tls_handshakes = 0;
    std::uint64_t tls_resumed = 0;
};

class HttpsClient;

namespace detail {
struct ClientCore;
} // namespace detail

// An open response whose body is read chunk by chunk. Owns its connection:
// on destruction a fully read keep-alive response goes back to the pool,
// anything else (error, cancellation, unread body) closes the socket.
class Stream {
public:
    Stream(Stream&&) noexcept;
    Stream& operator=(Stream&&) noexcept;
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;
    ~Stream();

    [[nodiscard]] unsigned status() const noexcept;
    [[nodiscard]] const std::vector<Header>& headers() const noexcept;
    [[nodiscard]] const std::string& url() const noexcept;
    [[nodiscard]] std::optional<std::uint64_t> content_length() const noexcept;
    // False after a HEAD and with a 1xx, 204 or 304, which never have one, whatever their headers
    // say: those describe what a GET would bring.
    [[nodiscard]] bool has_body() const noexcept;
    // Once read() has given the end: only Request::close_ends_body made it one.
    [[nodiscard]] bool maybe_cut() const noexcept;

    // The next body bytes, an empty span at the end of the body. The span points
    // into the connection's fixed 64 KB buffer and is valid until the next read().
    // Honours the awaiting coroutine's cancellation slot (terminal cancellation
    // closes the socket at once: the provider sees the disconnect).
    [[nodiscard]] boost::asio::awaitable<std::expected<std::span<const char>, Error>> read();

private:
    friend class HttpsClient;
    friend struct detail::ClientCore;
    struct Impl;
    explicit Stream(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

// HTTP/1.1 client on Beast + Asio coroutines: keep-alive pool per (scheme, host,
// port, proxy), TLS session resumption, happy eyeballs, a DNS cache, idle read
// timeouts, HTTPS_PROXY via CONNECT, redirects. Spec: docs/idea/16-systems-tricks.md
// § Sockets and HTTP. Safe to share across strands and threads, but each request
// must itself run on a strand or a single-threaded io_context: its timeout handler
// and its I/O run on the awaiting executor, and Beast does not lock. Sockets bind to
// the awaiting coroutine's executor, so the client and every Stream must be
// destroyed before that executor's io_context.
class HttpsClient {
public:
    explicit HttpsClient(ClientOptions options = {});
    HttpsClient(const HttpsClient&) = delete;
    HttpsClient& operator=(const HttpsClient&) = delete;
    HttpsClient(HttpsClient&&) noexcept = default;
    HttpsClient& operator=(HttpsClient&&) noexcept = default;
    ~HttpsClient();

    // Send and read the whole body (capped at max_body), as stream() does. Asks for gzip, unless
    // the caller sends an Accept-Encoding of its own; open() and stream() never do: a compressed
    // event stream arrives later.
    [[nodiscard]] boost::asio::awaitable<std::expected<Response, Error>> request(Request request);

    // Send and return once the response head arrived; the body is pulled with read().
    // Redirects are followed before the head is returned.
    [[nodiscard]] boost::asio::awaitable<std::expected<Stream, Error>> open(Request request);

    // Convenience over open(): a 2xx body goes to `on_chunk` as it arrives; any other status's
    // body is collected (≤ 1 MiB) into Response::body so the caller can read the provider's
    // error, as much of it as comes: an error's body cut short or stalled (error_body_wait) is no
    // error of its own. A packed body is unpacked, asked for or not, unless the caller sends an
    // Accept-Encoding. After Next::done nothing that follows reaches `on_chunk` or fails the call.
    [[nodiscard]] boost::asio::awaitable<std::expected<Response, Error>> stream(Request request,
                                                                                OnChunk on_chunk);

    // The pre-warm (16 § Startup): resolves `url`'s host, connects and finishes TLS (through the
    // proxy's CONNECT when there is one), and leaves the connection in the pool for the first
    // request to that origin. Nothing is sent. Does nothing when an idle connection is pooled
    // already. Honours the awaiting coroutine's cancellation. Run it on the io_context the
    // requests run on: sockets are pooled per io_context. Whether it opened one.
    [[nodiscard]] boost::asio::awaitable<std::expected<bool, Error>> warm(std::string url);

    [[nodiscard]] ClientStats stats() const;

private:
    // `unpack`: undo the body's Content-Encoding, on the caller's behalf. Code::too_large past
    // `most` bytes of body on the wire.
    boost::asio::awaitable<std::expected<Response, Error>>
    exchange(Request request, bool unpack, std::size_t most, OnChunk on_chunk);

    std::shared_ptr<detail::ClientCore> impl_;
};

} // namespace lol::net
