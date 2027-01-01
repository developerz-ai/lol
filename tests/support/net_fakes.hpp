#pragma once

// Test doubles for lol::net and its users (provider fixture replay):
//   TestCa         an in-memory CA + a leaf for localhost/127.0.0.1, written to a temp dir
//   FakeServer     a scripted HTTP(S)/1.1 server on 127.0.0.1:0, own thread
//   FakeProxy      an HTTP proxy on 127.0.0.1:0: CONNECT tunnels + absolute-form requests
//   FakeResolver   a HostResolver from a table that can hold a host's lookups (stalled DNS)
//   run()          drive one coroutine to completion on an io_context
// Scripts are raw bytes, so a test controls the exact wire: chunk splits, CRLF,
// truncation, pauses, mid-chunk closes.

#include "lol/net/https_client.hpp"

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/empty_body.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace lol::test::net {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
using asio::ip::tcp;

// ---- running coroutines -----------------------------------------------------------

namespace detail {

template <class T>
asio::awaitable<void> store(asio::awaitable<T> task, std::optional<T>* out) {
    out->emplace(co_await std::move(task));
}

} // namespace detail

// Runs `task` on `ioc` until it finishes; rethrows what it threw. Works for results
// that are not default-constructible (co_spawn's own handler needs that).
template <class T>
T run(asio::io_context& ioc, asio::awaitable<T> task) {
    std::optional<T> result;
    std::exception_ptr error;
    asio::co_spawn(ioc, detail::store(std::move(task), &result), [&](std::exception_ptr e) {
        error = std::move(e);
    });
    ioc.restart();
    ioc.run();
    if (error) {
        std::rethrow_exception(error);
    }
    if (!result) {
        throw std::logic_error("coroutine did not finish");
    }
    return std::move(*result);
}

// ---- certificates -----------------------------------------------------------------

namespace detail {

struct PkeyFree {
    void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
};

struct X509Free {
    void operator()(X509* p) const noexcept { X509_free(p); }
};

struct BioFree {
    void operator()(BIO* p) const noexcept { BIO_free(p); }
};

using Pkey = std::unique_ptr<EVP_PKEY, PkeyFree>;
using Cert = std::unique_ptr<X509, X509Free>;
using Bio = std::unique_ptr<BIO, BioFree>;

inline void check(bool ok, const char* what) {
    if (!ok) {
        throw std::runtime_error(std::string("OpenSSL test cert: ") + what);
    }
}

inline Pkey make_key() {
    Pkey key(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"));
    check(key != nullptr, "keygen");
    return key;
}

inline void add_ext(X509* cert, X509* issuer, int nid, const char* value) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer, cert, nullptr, nullptr, 0);
    X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
    check(ext != nullptr, "extension");
    check(X509_add_ext(cert, ext, -1) == 1, "add extension");
    X509_EXTENSION_free(ext);
}

// Without `san` a CA's; without `issuer` one that signs itself.
inline Cert make_cert(EVP_PKEY* key,
                      const char* cn,
                      X509* issuer,
                      EVP_PKEY* issuer_key,
                      long serial,
                      const char* san) {
    Cert cert(X509_new());
    check(cert != nullptr, "X509_new");
    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), serial);
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), -3600);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 86400);
    X509_set_pubkey(cert.get(), key);
    X509_NAME* name = X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(
        name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(cn), -1, -1, 0);
    X509* signer = issuer != nullptr ? issuer : cert.get();
    X509_set_issuer_name(cert.get(), X509_get_subject_name(signer));
    if (san == nullptr) {
        add_ext(cert.get(), signer, NID_basic_constraints, "critical,CA:TRUE");
        add_ext(cert.get(), signer, NID_key_usage, "critical,keyCertSign,cRLSign");
    } else {
        add_ext(cert.get(), signer, NID_basic_constraints, "critical,CA:FALSE");
        add_ext(cert.get(), signer, NID_subject_alt_name, san);
        add_ext(cert.get(), signer, NID_ext_key_usage, "serverAuth");
    }
    check(X509_sign(cert.get(), issuer_key, EVP_sha256()) > 0, "sign");
    return cert;
}

inline std::string to_pem(X509* cert) {
    const Bio bio(BIO_new(BIO_s_mem()));
    check(PEM_write_bio_X509(bio.get(), cert) == 1, "PEM cert");
    char* data = nullptr;
    const long n = BIO_get_mem_data(bio.get(), &data);
    return {data, static_cast<std::size_t>(n)};
}

inline std::string to_pem(EVP_PKEY* key) {
    const Bio bio(BIO_new(BIO_s_mem()));
    check(PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr) == 1,
          "PEM key");
    char* data = nullptr;
    const long n = BIO_get_mem_data(bio.get(), &data);
    return {data, static_cast<std::size_t>(n)};
}

} // namespace detail

// A throwaway CA and a server certificate it signed, by default for localhost and 127.0.0.1.
struct TestCa {
    std::string ca_pem;
    std::string leaf_pem;
    std::string leaf_key_pem;
    std::string middle_pem{}; // generate_with_middle

    static TestCa generate(const char* san = "DNS:localhost,IP:127.0.0.1",
                           const char* name = "lol test CA") {
        auto ca_key = detail::make_key();
        auto ca = detail::make_cert(ca_key.get(), name, nullptr, ca_key.get(), 1, nullptr);
        auto leaf_key = detail::make_key();
        auto leaf = detail::make_cert(leaf_key.get(), "localhost", ca.get(), ca_key.get(), 2, san);
        return {.ca_pem = detail::to_pem(ca.get()),
                .leaf_pem = detail::to_pem(leaf.get()),
                .leaf_key_pem = detail::to_pem(leaf_key.get())};
    }

    // With a second CA between the first and the server's certificate; the server sends it.
    static TestCa generate_with_middle() {
        auto ca_key = detail::make_key();
        auto ca = detail::make_cert(ca_key.get(), "lol test CA", nullptr, ca_key.get(), 1, nullptr);
        auto middle_key = detail::make_key();
        auto middle = detail::make_cert(
            middle_key.get(), "lol test middle CA", ca.get(), ca_key.get(), 2, nullptr);
        auto leaf_key = detail::make_key();
        auto leaf = detail::make_cert(leaf_key.get(),
                                      "localhost",
                                      middle.get(),
                                      middle_key.get(),
                                      3,
                                      "DNS:localhost,IP:127.0.0.1");
        return {.ca_pem = detail::to_pem(ca.get()),
                .leaf_pem = detail::to_pem(leaf.get()) + detail::to_pem(middle.get()),
                .leaf_key_pem = detail::to_pem(leaf_key.get()),
                .middle_pem = detail::to_pem(middle.get())};
    }

    // The first certificate in `pem` as DER.
    static std::string der(const std::string& pem) {
        const detail::Bio bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
        const detail::Cert cert(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr));
        detail::check(cert != nullptr, "PEM_read_bio_X509");
        std::string out(static_cast<std::size_t>(i2d_X509(cert.get(), nullptr)), '\0');
        auto* at = reinterpret_cast<unsigned char*>(out.data());
        detail::check(i2d_X509(cert.get(), &at) > 0, "i2d_X509");
        return out;
    }

    // Writes the CA into `dir` under its subject hash, as a distro's certificate directory has it,
    // and returns the directory, for ClientOptions::ca_dir.
    [[nodiscard]] std::string write_hashed(const std::filesystem::path& dir) const {
        const detail::Bio bio(BIO_new_mem_buf(ca_pem.data(), static_cast<int>(ca_pem.size())));
        const detail::Cert cert(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr));
        detail::check(cert != nullptr, "PEM_read_bio_X509");
        int ok = 0;
        const auto hash =
            X509_NAME_hash_ex(X509_get_subject_name(cert.get()), nullptr, nullptr, &ok);
        detail::check(ok == 1, "subject hash");
        std::ofstream(dir / std::format("{:08x}.0", hash)) << ca_pem;
        return dir.string();
    }

    // Writes the CA to `dir/<name>` and returns the path, for ClientOptions::ca_file.
    [[nodiscard]] std::string write_ca(const std::filesystem::path& dir,
                                       std::string_view name = "ca.pem") const {
        const auto path = dir / name;
        std::ofstream(path) << ca_pem;
        return path.string();
    }
};

// ---- scripted server ---------------------------------------------------------------

struct Send {
    std::string bytes;
};

struct Pause {
    std::chrono::milliseconds duration;
};

struct Close {}; // close the connection now

struct AwaitClose {}; // read until the client closes; records when (FakeServer::peer_closes)

struct Call { // run on the server's thread, after what came before it was written
    std::function<void()> call;
};

using Action = std::variant<Send, Pause, Close, AwaitClose, Call>;
using Script = std::vector<Action>;

struct Received {
    std::string method;
    std::string target;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    [[nodiscard]] std::optional<std::string> header(std::string_view name) const {
        for (const auto& [key, value] : headers) {
            if (beast::iequals(key, name)) {
                return value;
            }
        }
        return std::nullopt;
    }
};

// A complete response with Content-Length.
inline std::string
http_response(unsigned status, std::string_view body = {}, std::string_view extra_headers = {}) {
    return std::format("HTTP/1.1 {} X\r\nContent-Length: {}\r\n{}\r\n{}",
                       status,
                       body.size(),
                       extra_headers,
                       body);
}

// One chunked-encoding frame; an empty `data` is the terminating chunk.
inline std::string chunk(std::string_view data) {
    return data.empty() ? std::string("0\r\n\r\n")
                        : std::format("{:x}\r\n{}\r\n", data.size(), data);
}

inline std::string chunked_head(unsigned status, std::string_view content_type) {
    return std::format("HTTP/1.1 {} X\r\nContent-Type: {}\r\nTransfer-Encoding: chunked\r\n\r\n",
                       status,
                       content_type);
}

// An SSE body sent in chunks of `piece` bytes (0 = one chunk), each its own write.
inline Script sse_script(std::string_view body, std::size_t piece = 0) {
    Script script{Send{chunked_head(200, "text/event-stream")}};
    if (piece == 0) {
        piece = body.size();
    }
    for (std::size_t at = 0; at < body.size(); at += piece) {
        script.emplace_back(Send{chunk(body.substr(at, piece))});
    }
    script.emplace_back(Send{chunk({})});
    return script;
}

class FakeServer {
public:
    using Handler = std::function<Script(const Received&)>;

    // Plain HTTP unless `ca` is given (then TLS with its leaf certificate). `tls_version`: the only
    // one it speaks (TLS1_2_VERSION); 0 = any.
    explicit FakeServer(Handler handler, const TestCa* ca = nullptr, int tls_version = 0)
        : handler_(std::move(handler))
        , acceptor_(ioc_, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)) {
        if (ca != nullptr) {
            tls_.emplace(ssl::context::tls_server);
            tls_->use_certificate_chain(asio::buffer(ca->leaf_pem));
            tls_->use_private_key(asio::buffer(ca->leaf_key_pem), ssl::context::pem);
            if (tls_version != 0) {
                detail::check(
                    SSL_CTX_set_min_proto_version(tls_->native_handle(), tls_version) == 1 &&
                        SSL_CTX_set_max_proto_version(tls_->native_handle(), tls_version) == 1,
                    "TLS version");
            }
        }
        asio::co_spawn(ioc_, accept_loop(), asio::detached);
        thread_ = std::thread([this] { ioc_.run(); });
    }

    FakeServer(const FakeServer&) = delete;
    FakeServer& operator=(const FakeServer&) = delete;
    FakeServer(FakeServer&&) = delete;
    FakeServer& operator=(FakeServer&&) = delete;

    ~FakeServer() {
        ioc_.stop();
        thread_.join();
    }

    [[nodiscard]] std::uint16_t port() const { return acceptor_.local_endpoint().port(); }

    [[nodiscard]] std::string url(std::string_view path = "/",
                                  std::string_view host = "127.0.0.1") const {
        return std::format("{}://{}:{}{}", tls_ ? "https" : "http", host, port(), path);
    }

    [[nodiscard]] std::vector<Received> requests() const {
        const std::scoped_lock lock(mutex_);
        return requests_;
    }

    [[nodiscard]] std::size_t connections() const { return connections_.load(); }

    // The host each TLS connection asked for (SNI), empty where it named none.
    [[nodiscard]] std::vector<std::string> names() const {
        const std::scoped_lock lock(mutex_);
        return names_;
    }

    [[nodiscard]] std::vector<std::chrono::steady_clock::time_point> peer_closes() const {
        const std::scoped_lock lock(mutex_);
        return peer_closes_;
    }

private:
    asio::awaitable<void> accept_loop() {
        for (;;) {
            auto awaited = co_await acceptor_.async_accept(asio::as_tuple(asio::use_awaitable));
            auto& [ec, socket] = awaited;
            if (ec) {
                co_return;
            }
            ++connections_;
            asio::co_spawn(ioc_, session(std::move(socket)), asio::detached);
        }
    }

    asio::awaitable<void> session(tcp::socket socket) {
        if (!tls_) {
            co_await serve(socket);
            co_return;
        }
        ssl::stream<tcp::socket> stream(std::move(socket), *tls_);
        auto awaited = co_await stream.async_handshake(ssl::stream_base::server,
                                                       asio::as_tuple(asio::use_awaitable));
        auto& [ec] = awaited;
        if (!ec) {
            {
                const char* const name =
                    SSL_get_servername(stream.native_handle(), TLSEXT_NAMETYPE_host_name);
                const std::scoped_lock lock(mutex_);
                names_.emplace_back(name == nullptr ? "" : name);
            }
            co_await serve(stream);
        }
    }

    template <class Stream>
    asio::awaitable<void> serve(Stream& stream) {
        constexpr auto kTuple = asio::as_tuple(asio::use_awaitable);
        beast::flat_buffer buffer;
        for (;;) {
            http::request<http::string_body> req;
            auto awaited = co_await http::async_read(stream, buffer, req, kTuple);
            auto& [ec, n] = awaited;
            if (ec) {
                co_return;
            }
            Received got{.method = std::string(req.method_string()),
                         .target = std::string(req.target()),
                         .headers = {},
                         .body = req.body()};
            for (const auto& field : req) {
                got.headers.emplace_back(std::string(field.name_string()),
                                         std::string(field.value()));
            }
            {
                const std::scoped_lock lock(mutex_);
                requests_.push_back(got);
            }
            for (auto& action : handler_(got)) {
                if (auto* send = std::get_if<Send>(&action)) {
                    auto wrote =
                        co_await asio::async_write(stream, asio::buffer(send->bytes), kTuple);
                    auto& [wec, wn] = wrote;
                    if (wec) {
                        co_return;
                    }
                } else if (auto* pause = std::get_if<Pause>(&action)) {
                    asio::steady_timer timer(ioc_, pause->duration);
                    (void)co_await timer.async_wait(kTuple);
                } else if (auto* step = std::get_if<Call>(&action)) {
                    step->call();
                } else if (std::holds_alternative<Close>(action)) {
                    co_return;
                } else {
                    std::array<char, 256> sink{};
                    for (;;) {
                        auto rest = co_await stream.async_read_some(asio::buffer(sink), kTuple);
                        auto& [rec, rn] = rest;
                        if (rec) {
                            break;
                        }
                    }
                    const std::scoped_lock lock(mutex_);
                    peer_closes_.push_back(std::chrono::steady_clock::now());
                    co_return;
                }
            }
            if (!req.keep_alive()) {
                co_return;
            }
        }
    }

    Handler handler_;
    asio::io_context ioc_;
    tcp::acceptor acceptor_;
    std::optional<ssl::context> tls_;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<Received> requests_;
    std::vector<std::string> names_;
    std::vector<std::chrono::steady_clock::time_point> peer_closes_;
    std::atomic<std::size_t> connections_{0};
};

// ---- name lookups -------------------------------------------------------------------

// A HostResolver answering from a table, which can hold a host's lookups until release().
// Its state is shared with the lookup threads, so a lookup the client stopped waiting for can
// still finish after the test moved on; the destructor releases every held host.
class FakeResolver {
public:
    explicit FakeResolver(std::map<std::string, std::string> answers)
        : state_(std::make_shared<State>()) {
        state_->answers = std::move(answers);
    }

    FakeResolver(const FakeResolver&) = delete;
    FakeResolver& operator=(const FakeResolver&) = delete;
    FakeResolver(FakeResolver&&) = delete;
    FakeResolver& operator=(FakeResolver&&) = delete;

    ~FakeResolver() { release(); }

    void hold(const std::string& host) {
        const std::scoped_lock lock(state_->mutex);
        state_->held.insert(host);
    }

    void release() {
        {
            const std::scoped_lock lock(state_->mutex);
            state_->held.clear();
        }
        state_->changed.notify_all();
    }

    [[nodiscard]] int calls(const std::string& host) const {
        const std::scoped_lock lock(state_->mutex);
        const auto it = state_->calls.find(host);
        return it == state_->calls.end() ? 0 : it->second;
    }

    [[nodiscard]] lol::net::HostResolver resolver() const {
        return [state =
                    state_](const std::string& host,
                            std::uint16_t) -> std::expected<std::vector<std::string>, std::string> {
            std::unique_lock lock(state->mutex);
            ++state->calls[host];
            state->changed.notify_all();
            state->changed.wait(lock, [&] { return !state->held.contains(host); });
            const auto it = state->answers.find(host);
            if (it == state->answers.end()) {
                return std::unexpected("no such host");
            }
            return std::vector<std::string>{it->second};
        };
    }

    // Blocks until `host` has been asked for `n` times.
    void wait_for_calls(const std::string& host, int n) const {
        std::unique_lock lock(state_->mutex);
        state_->changed.wait(lock, [&] { return state_->calls[host] >= n; });
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        std::map<std::string, std::string> answers;
        std::set<std::string> held;
        std::map<std::string, int> calls;
    };

    std::shared_ptr<State> state_;
};

// ---- proxy -----------------------------------------------------------------------

class FakeProxy {
public:
    struct Seen {
        std::string method;
        std::string target;
        std::optional<std::string> proxy_authorization;
    };

    // `connect_status` 200 opens tunnels; anything else is answered and closed.
    // Absolute-form (plain http) requests are answered with `forward_body`.
    explicit FakeProxy(unsigned connect_status = 200, std::string forward_body = "via proxy")
        : connect_status_(connect_status)
        , forward_body_(std::move(forward_body))
        , acceptor_(ioc_, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)) {
        asio::co_spawn(ioc_, accept_loop(), asio::detached);
        thread_ = std::thread([this] { ioc_.run(); });
    }

    FakeProxy(const FakeProxy&) = delete;
    FakeProxy& operator=(const FakeProxy&) = delete;
    FakeProxy(FakeProxy&&) = delete;
    FakeProxy& operator=(FakeProxy&&) = delete;

    ~FakeProxy() {
        ioc_.stop();
        thread_.join();
    }

    [[nodiscard]] std::string url(std::string_view userinfo = {}) const {
        return std::format("http://{}{}127.0.0.1:{}",
                           userinfo,
                           userinfo.empty() ? "" : "@",
                           acceptor_.local_endpoint().port());
    }

    [[nodiscard]] std::vector<Seen> seen() const {
        const std::scoped_lock lock(mutex_);
        return seen_;
    }

private:
    asio::awaitable<void> accept_loop() {
        for (;;) {
            auto awaited = co_await acceptor_.async_accept(asio::as_tuple(asio::use_awaitable));
            auto& [ec, socket] = awaited;
            if (ec) {
                co_return;
            }
            asio::co_spawn(
                ioc_, session(std::make_shared<tcp::socket>(std::move(socket))), asio::detached);
        }
    }

    static asio::awaitable<void> pump(std::shared_ptr<tcp::socket> from,
                                      std::shared_ptr<tcp::socket> to) {
        constexpr auto kTuple = asio::as_tuple(asio::use_awaitable);
        std::array<char, 16384> buf{};
        for (;;) {
            auto awaited = co_await from->async_read_some(asio::buffer(buf), kTuple);
            auto& [ec, n] = awaited;
            if (ec) {
                break;
            }
            auto wrote = co_await asio::async_write(*to, asio::buffer(buf.data(), n), kTuple);
            auto& [wec, wn] = wrote;
            if (wec) {
                break;
            }
        }
        boost::system::error_code ignored; // tearing the tunnel down either way
        to->shutdown(tcp::socket::shutdown_send, ignored);
    }

    asio::awaitable<void> session(std::shared_ptr<tcp::socket> client) {
        constexpr auto kTuple = asio::as_tuple(asio::use_awaitable);
        beast::flat_buffer buffer;
        http::request<http::string_body> req;
        if (auto got = co_await http::async_read(*client, buffer, req, kTuple); std::get<0>(got)) {
            co_return;
        }
        Seen seen{.method = std::string(req.method_string()),
                  .target = std::string(req.target()),
                  .proxy_authorization = std::nullopt};
        if (auto it = req.find(http::field::proxy_authorization); it != req.end()) {
            seen.proxy_authorization = std::string(it->value());
        }
        {
            const std::scoped_lock lock(mutex_);
            seen_.push_back(seen);
        }
        if (req.method() != http::verb::connect) {
            const auto reply = http_response(200, forward_body_, "Connection: close\r\n");
            (void)co_await asio::async_write(*client, asio::buffer(reply), kTuple);
            co_return;
        }
        if (connect_status_ != 200) {
            const auto reply = http_response(connect_status_, "denied", "Connection: close\r\n");
            (void)co_await asio::async_write(*client, asio::buffer(reply), kTuple);
            co_return;
        }
        const std::string target(req.target());
        const auto colon = target.rfind(':');
        auto upstream = std::make_shared<tcp::socket>(ioc_);
        boost::system::error_code name; // a test server's: it is here, as the name says nowhere
        auto address = asio::ip::make_address(target.substr(0, colon), name);
        if (name) {
            address = asio::ip::address_v4::loopback();
        }
        const tcp::endpoint ep(address,
                               static_cast<std::uint16_t>(std::stoi(target.substr(colon + 1))));
        if (auto got = co_await upstream->async_connect(ep, kTuple); std::get<0>(got)) {
            const auto reply = http_response(502);
            (void)co_await asio::async_write(*client, asio::buffer(reply), kTuple);
            co_return;
        }
        const std::string ok = "HTTP/1.1 200 Connection Established\r\n\r\n";
        (void)co_await asio::async_write(*client, asio::buffer(ok), kTuple);
        asio::co_spawn(ioc_, pump(client, upstream), asio::detached);
        co_await pump(upstream, client);
    }

    unsigned connect_status_;
    std::string forward_body_;
    asio::io_context ioc_;
    tcp::acceptor acceptor_;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<Seen> seen_;
};

} // namespace lol::test::net
