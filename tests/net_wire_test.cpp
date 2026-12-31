// The wire as it is: a server that answers early, dies half way or packs a reply nobody asked it to
// pack, a network that goes away, an Esc at every step, and replies cut at every byte. For the cuts
// the oracle is the same reply sent whole.
#include "lol/net/https_client.hpp"
#include "lol/net/sse.hpp"
#include "lol/os/process.hpp"

#include "support/compress.hpp"
#include "support/net_fakes.hpp"
#include "support/platform.hpp"
#include "support/sse_spec.hpp"
#include "support/temp_dir.hpp"
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
using asio::ip::tcp;
using namespace std::chrono_literals;
using lol::net::ClientOptions;
using lol::net::Code;
using lol::net::Error;
using lol::net::HttpsClient;
using lol::net::Method;
using lol::net::Next;
using lol::net::Response;
using lol::test::by_the_book;
using lol::test::TempDir;
using lol::test::net::AwaitClose;
using lol::test::net::chunk;
using lol::test::net::chunked_head;
using lol::test::net::Close;
using lol::test::net::FakeProxy;
using lol::test::net::FakeServer;
using lol::test::net::http_response;
using lol::test::net::Received;
using lol::test::net::run;
using lol::test::net::Script;
using lol::test::net::Send;
using lol::test::net::TestCa;

using Result = std::expected<Response, Error>;

// A server that does with each connection, one after the other, just what the test says: blocking
// calls on a thread of its own, so a test controls every write. The socket closes when `talk`
// returns.
class RawServer {
public:
    using Talk = std::function<void(tcp::socket&)>;

    explicit RawServer(Talk talk, const std::string& address = "127.0.0.1", std::uint16_t port = 0)
        : acceptor_(ioc_, tcp::endpoint(asio::ip::make_address(address), port))
        , end_(acceptor_.local_endpoint())
        , thread_([this, talk = std::move(talk)] { serve(talk); }) {}

    RawServer(const RawServer&) = delete;
    RawServer& operator=(const RawServer&) = delete;
    RawServer(RawServer&&) = delete;
    RawServer& operator=(RawServer&&) = delete;

    ~RawServer() {
        done_ = true;
        boost::system::error_code ignored; // only wakes accept()
        tcp::socket(ioc_).connect(end_, ignored);
        thread_.join();
    }

    [[nodiscard]] std::uint16_t port() const { return end_.port(); }

    [[nodiscard]] std::string url(std::string_view path = "/") const {
        return std::format("http://127.0.0.1:{}{}", port(), path);
    }

private:
    void serve(const Talk& talk) {
        for (;;) {
            tcp::socket socket(ioc_);
            boost::system::error_code ec;
            acceptor_.accept(socket, ec);
            if (ec || done_) {
                return;
            }
            socket.set_option(tcp::no_delay(true), ec);
            talk(socket);
        }
    }

    asio::io_context ioc_;
    tcp::acceptor acceptor_;
    tcp::endpoint end_;
    std::atomic<bool> done_{false};
    std::thread thread_;
};

// Takes a request's head, byte by byte, so that whatever follows it stays unread.
void read_head(tcp::socket& socket) {
    std::string head;
    char byte = 0;
    boost::system::error_code ec;
    while (!head.ends_with("\r\n\r\n") && !ec) {
        asio::read(socket, asio::buffer(&byte, 1), ec);
        head.push_back(byte);
    }
}

void write_text(tcp::socket& socket, std::string_view text) {
    boost::system::error_code ignored; // the client may have gone, which is what some tests want
    asio::write(socket, asio::buffer(text), ignored);
}

// This process's own socket whose far end is `port`: the client's.
int client_fd(std::uint16_t port) {
    for (int fd = 3; fd < 4096; ++fd) {
        sockaddr_in peer{};
        socklen_t size = sizeof peer;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API
        if (::getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &size) == 0 &&
            peer.sin_family == AF_INET && ntohs(peer.sin_port) == port) {
            return fd;
        }
    }
    return -1;
}

// A streamed body, whole.
Result streamed(HttpsClient& client, lol::net::Request request, std::string& body) {
    asio::io_context ioc;
    return run(ioc, client.stream(std::move(request), [&](std::span<const char> piece) {
        body.append(piece.data(), piece.size());
        return Next::more;
    }));
}

Result fetched(HttpsClient& client, lol::net::Request request) {
    asio::io_context ioc;
    return run(ioc, client.request(std::move(request)));
}

} // namespace

// ---- a server that answers and does not wait ------------------------------------------

TEST_CASE("wire: a server that refuses a request before it took it whole is heard",
          "[net][client]") {
    // A 413 or a 401 comes after the head; then the server closes, and the rest of the body meets
    // a broken pipe. What it said is in the socket.
    std::atomic<int> seen{0};
    const RawServer server([&](tcp::socket& socket) {
        read_head(socket);
        ++seen;
        write_text(socket, http_response(413, R"({"error":"too large"})", "X-Why: size\r\n"));
    });
    HttpsClient client;
    std::string body;
    const auto big = [&] {
        return lol::net::Request{.method = Method::post,
                                 .url = server.url("/v1/messages"),
                                 .body = std::string(std::size_t{32} << 20U, 'x'),
                                 .replay_unanswered = true};
    };
    const auto res = streamed(client, big(), body);
    REQUIRE(res.has_value());
    CHECK(res->status == 413);
    CHECK(res->body == R"({"error":"too large"})");
    CHECK(res->header("x-why") == "size");

    // Half a request went out on it: the next one needs a connection of its own.
    const auto next = streamed(client, big(), body);
    REQUIRE(next.has_value());
    CHECK(next->status == 413);
    CHECK(client.stats().reused == 0);
    CHECK(seen == 2);
}

TEST_CASE("wire: an error reply whose body is cut short keeps its status", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{Send{"HTTP/1.1 429 X\r\nRetry-After: 7\r\nContent-Length: 500\r\n\r\n"
                           R"({"error":"slow down)"},
                      Close{}};
    });
    HttpsClient client;
    std::string body;
    for (const auto& res :
         {streamed(client, {.method = Method::post, .url = server.url(), .body = "{}"}, body),
          fetched(client, {.url = server.url()})}) {
        REQUIRE(res.has_value());
        CHECK(res->status == 429);
        CHECK(res->header("retry-after") == "7");
        CHECK(res->body == R"({"error":"slow down)");
    }
    CHECK(body.empty());
}

TEST_CASE("wire: an error reply whose body never comes is not waited for", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{Send{"HTTP/1.1 503 X\r\nContent-Length: 500\r\n\r\n"}, AwaitClose{}};
    });
    HttpsClient client({.error_body_wait = 50ms});
    std::string body;
    // The model's first byte may take minutes; the reason of an error may not.
    const auto start = std::chrono::steady_clock::now();
    const auto res = streamed(client,
                              {.method = Method::post,
                               .url = server.url(),
                               .body = "{}",
                               .idle_timeout = 60s,
                               .first_byte_timeout = 60s},
                              body);
    REQUIRE(res.has_value());
    CHECK(res->status == 503);
    CHECK(res->body.empty());
    CHECK(std::chrono::steady_clock::now() - start < 30s);
}

TEST_CASE("wire: an error reply whose body drips is not waited for to its end", "[net][client]") {
    // Each byte comes well within any wait for the next one: only a limit on the whole ends it.
    std::atomic<bool> left = false;
    const RawServer server([&](tcp::socket& socket) {
        read_head(socket);
        write_text(socket, "HTTP/1.1 503 X\r\nContent-Length: 1000000\r\n\r\n");
        for (int i = 0; i < 1'000 && !left; ++i) {
            write_text(socket, "x");
            std::this_thread::sleep_for(10ms);
        }
    });
    HttpsClient client({.error_body_wait = 200ms});
    std::string body;
    const auto start = std::chrono::steady_clock::now();
    const auto res = streamed(client, {.url = server.url(), .idle_timeout = 60s}, body);
    const auto took = std::chrono::steady_clock::now() - start;
    left = true;
    REQUIRE(res.has_value());
    CHECK(res->status == 503);
    CHECK(res->body.starts_with("x")); // what came of the reason
    CHECK(took < 5s);                  // the server drips for 10 s
}

TEST_CASE("wire: a stream packed without being asked is unpacked", "[net][client][sse]") {
    // A gateway that passes its upstream's `Content-Encoding: gzip` on to a client that never
    // asked for one.
    const std::string events = "data: {\"a\":1}\n\ndata: [DONE]\n\n";
    std::atomic<bool> asked = false; // Catch2 assertions are for the test's own thread
    const auto packs = [&](unsigned status, std::string_view coding) {
        return [&events, &asked, status, coding](const Received& r) {
            asked = asked || r.header("accept-encoding").has_value();
            const auto packed = lol::test::gzip(events);
            Script script{Send{std::format("HTTP/1.1 {} X\r\nContent-Encoding: {}\r\n"
                                           "Transfer-Encoding: chunked\r\n\r\n",
                                           status,
                                           coding)}};
            for (std::size_t at = 0; at < packed.size(); at += 7) {
                script.emplace_back(Send{chunk(std::string_view(packed).substr(at, 7))});
            }
            script.emplace_back(Send{chunk({})});
            return script;
        };
    };
    HttpsClient client;
    SECTION("a reply") {
        const FakeServer server(packs(200, "gzip"));
        std::string body;
        const auto res = streamed(client, {.url = server.url()}, body);
        REQUIRE(res.has_value());
        CHECK(body == events);
    }
    SECTION("an error's body") {
        const FakeServer server(packs(400, "gzip"));
        std::string body;
        const auto res = streamed(client, {.url = server.url()}, body);
        REQUIRE(res.has_value());
        CHECK(res->status == 400);
        CHECK(res->body == events);
    }
    SECTION("a coding lol cannot read is named, not handed on as text") {
        const FakeServer server(packs(200, "br"));
        std::string body;
        const auto res = streamed(client, {.url = server.url()}, body);
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::protocol);
        CHECK(res.error().message.contains("br"));
        CHECK(res.error().sent);
        CHECK(body.empty());
    }
    CHECK_FALSE(asked);
}

// ---- a network that goes away -----------------------------------------------------------

TEST_CASE("wire: a connection the kernel gives up on is a timeout, not malformed HTTP",
          "[net][client][linux]") {
#if !defined(__linux__)
    SKIP("macOS never gives up on a peer whose kernel still answers, as one on this machine does");
#else
    // ETIMEDOUT, as when a Wi-Fi goes: `protocol` would end a run that only has to ask again, and
    // `closed` says that the server took nothing, which leaves the reply it may be billing for out
    // of --max-cost. Whether it had the whole request, `sent` says: more than a connection's
    // buffers hold (280 KiB) never left, 200 KiB did, and the peer takes 121 of them.
    const auto [bytes, sent] = GENERATE(std::pair{std::size_t{32} << 20U, false},
                                        std::pair{std::size_t{200} << 10U, true});
    CAPTURE(bytes);
    std::promise<void> over;
    std::atomic<bool> told = false;
    const RawServer server([&](tcp::socket& socket) {
        read_head(socket);
        // Reads nothing more. The client's kernel, told to wait 100 ms, then gives up.
        const unsigned wait_ms = 100;
        const int fd = client_fd(socket.local_endpoint().port());
        told = ::setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &wait_ms, sizeof wait_ms) == 0;
        over.get_future().wait_for(30s);
    });
    HttpsClient client;
    std::string body;
    const auto res = streamed(client,
                              {.method = Method::post,
                               .url = server.url(),
                               .body = std::string(bytes, 'x'),
                               .idle_timeout = 30s},
                              body);
    over.set_value();
    CHECK(told);
    REQUIRE_FALSE(res.has_value());
    INFO(res.error().message);
    CHECK(res.error().code == Code::timeout);
    CHECK(res.error().sent == sent);
#endif
}

TEST_CASE("wire: TLS broken in the middle of a reply is a TLS error, not malformed HTTP",
          "[net][client][tls]") {
    const auto ca = TestCa::generate();
    const TempDir dir;
    asio::ssl::context tls(asio::ssl::context::tls_server);
    tls.use_certificate_chain(asio::buffer(ca.leaf_pem));
    tls.use_private_key(asio::buffer(ca.leaf_key_pem), asio::ssl::context::pem);
    const RawServer server([&](tcp::socket& socket) {
        asio::ssl::stream<tcp::socket&> stream(socket, tls);
        boost::system::error_code ec;
        stream.handshake(asio::ssl::stream_base::server, ec);
        if (ec) {
            return;
        }
        std::array<char, 4096> request{};
        (void)stream.read_some(asio::buffer(request), ec);
        asio::write(stream, asio::buffer(chunked_head(200, "text/event-stream")), ec);
        asio::write(stream, asio::buffer(chunk("data: a\n\n")), ec);
        // An application record whose bytes no key of this connection made.
        write_text(socket, std::string("\x17\x03\x03\x00\x20", 5) + std::string(32, 'z'));
        std::array<char, 1> rest{};
        (void)socket.read_some(asio::buffer(rest), ec); // until the client closes
    });
    HttpsClient client({.ca_file = ca.write_ca(dir.path())});
    std::string body;
    const auto res =
        streamed(client, {.url = std::format("https://127.0.0.1:{}/", server.port())}, body);
    REQUIRE_FALSE(res.has_value());
    INFO(res.error().message);
    CHECK(res.error().code == Code::tls);
    CHECK(body == "data: a\n\n");
}

TEST_CASE("wire: the kernel notices a peer that is gone within two minutes", "[net][client]") {
    // Nothing else does while a model thinks: its first byte may take ten minutes.
    int idle = 0;
    int interval = 0;
    unsigned give_up_ms = 0;
    std::atomic<int> unread = -1; // options the kernel did not tell; set after the values above
    const RawServer server([&](tcp::socket& socket) {
        read_head(socket);
        const int fd = client_fd(socket.local_endpoint().port());
        socklen_t size = sizeof idle;
        int failed = 0;
#if defined(__APPLE__)
        failed -= ::getsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &idle, &size);
        failed -= ::getsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, &size);
        int times = 0;
        failed -= ::getsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &times, &size);
        give_up_ms = static_cast<unsigned>(idle + (times * interval)) * 1000;
#else
        failed -= ::getsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, &size);
        failed -= ::getsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, &size);
        size = sizeof give_up_ms;
        failed -= ::getsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &give_up_ms, &size);
#endif
        unread = failed;
        write_text(socket, http_response(200, "ok"));
    });
    HttpsClient client;
    REQUIRE(fetched(client, {.url = server.url()}).has_value());
    REQUIRE(unread == 0);
    CHECK(idle == 30);
    CHECK(interval <= 15);
    CHECK(give_up_ms >= 60'000); // a Wi-Fi that changes rooms comes back sooner
    CHECK(give_up_ms <= 120'000);
}

// ---- connections that rest in the pool ----------------------------------------------------

TEST_CASE("wire: a warmed connection the server gave up on is not used",
          "[net][client][pool][tls]") {
    // Most model APIs close one that brought no request within 15 s. The session tickets they sent
    // before are still unread then, so it does not look closed.
    const auto ca = TestCa::generate();
    const TempDir dir;
    asio::ssl::context tls(asio::ssl::context::tls_server);
    tls.use_certificate_chain(asio::buffer(ca.leaf_pem));
    tls.use_private_key(asio::buffer(ca.leaf_key_pem), asio::ssl::context::pem);
    std::atomic<int> connections{0};
    const RawServer server([&](tcp::socket& socket) {
        asio::ssl::stream<tcp::socket&> stream(socket, tls);
        boost::system::error_code ec;
        stream.handshake(asio::ssl::stream_base::server, ec);
        if (ec || ++connections == 1) {
            return;
        }
        std::array<char, 4096> request{};
        (void)stream.read_some(asio::buffer(request), ec);
        asio::write(stream, asio::buffer(http_response(200, "ok")), ec);
    });
    HttpsClient client({.ca_file = ca.write_ca(dir.path())});
    const auto url = std::format("https://127.0.0.1:{}/", server.port());
    asio::io_context ioc;
    REQUIRE(run(ioc, client.warm(url)).has_value());
    const int fd = client_fd(server.port());
    REQUIRE(fd >= 0);
    const auto end = std::chrono::steady_clock::now() + 20s;
    while (!lol::os::peer_closed(fd) && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(1ms);
    }
    // Never sent twice: on the closed one it would be lost.
    const auto res = run(ioc, client.request({.method = Method::post, .url = url, .body = "$"}));
    REQUIRE(res.has_value());
    CHECK(res->body == "ok");
    CHECK(client.stats().reused == 0);
}

TEST_CASE("wire: a connection idle for long serves a request that may be sent twice, and no other",
          "[net][client][pool]") {
    const FakeServer server([](const Received&) { return Script{Send{http_response(200, "ok")}}; });
    HttpsClient client({.pool_idle_timeout = 0ms}); // any is idle for long
    asio::io_context ioc;
    const auto ask = [&](Method method, bool again) {
        const auto res = run(
            ioc,
            client.request({.method = method, .url = server.url(), .replay_unanswered = again}));
        REQUIRE(res.has_value());
        return client.stats().connects;
    };
    CHECK(ask(Method::post, false) == 1);
    CHECK(ask(Method::post, false) == 2);
    const int kept = client_fd(server.port());
    REQUIRE(kept >= 0);
    if (!lol::os::last_heard(kept)) {
        SKIP("this kernel does not say when a peer was last heard: no old connection is trusted");
    }
    CHECK(ask(Method::post, true) == 2); // a model call
    CHECK(ask(Method::get, false) == 2);
    CHECK(client.stats().reused == 2);
}

TEST_CASE("wire: a server's word on how long it keeps a connection is taken",
          "[net][client][pool]") {
    // Node's servers close after 5 s. One used in that very moment loses the request.
    const auto [header, reused] =
        GENERATE(std::pair{"Keep-Alive: timeout=5\r\n", 0U}, // idle for 4.5 s below
                 std::pair{"Keep-Alive: timeout=5, max=100\r\n", 0U},
                 std::pair{"Keep-Alive: timeout=0\r\n", 0U},
                 std::pair{"Keep-Alive: timeout=60\r\n", 1U},
                 std::pair{"Keep-Alive: max=100\r\n", 1U},
                 std::pair{"Keep-Alive: timeout=soon\r\n", 1U},
                 std::pair{"", 1U});
    const FakeServer server(
        [&](const Received&) { return Script{Send{http_response(200, "ok", header)}}; });
    std::atomic<int> ms{0};
    HttpsClient client({.since_boot = [&] { return std::chrono::milliseconds{ms.load()}; }});
    asio::io_context ioc;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    ms = 4'500;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    INFO(header);
    CHECK(client.stats().reused == reused);
}

TEST_CASE("wire: a connection the machine slept on is as old as the night", "[net][client][pool]") {
    const FakeServer server([](const Received&) { return Script{Send{http_response(200, "ok")}}; });
    std::atomic<int> minutes{0}; // since boot; the steady clock stands still
    HttpsClient client({.since_boot = [&] { return std::chrono::minutes{minutes.load()}; }});
    asio::io_context ioc;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    minutes = 1; // less than what a machine that stays awake keeps one for
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().reused == 0);
}

// ---- names and addresses -----------------------------------------------------------------

namespace {

// This machine by another address than 127.0.0.1: of 127.0.0.0/8 macOS answers only that one.
#if defined(__APPLE__)
constexpr const char* kAlsoHere = "::1";
#else
constexpr const char* kAlsoHere = "127.0.0.2";
#endif

// Answers a host's lookups from a list a test may change.
struct Names {
    std::mutex mutex;
    std::vector<std::string> addresses;
    int asked = 0;

    lol::net::HostResolver resolver() {
        return [this](const std::string&,
                      std::uint16_t) -> std::expected<std::vector<std::string>, std::string> {
            const std::scoped_lock lock(mutex);
            ++asked;
            return addresses;
        };
    }
};

bool has_ipv6() {
    asio::io_context ioc;
    boost::system::error_code ec;
    tcp::acceptor probe(ioc);
    probe.open(tcp::v6(), ec);
    if (!ec) {
        probe.bind(tcp::endpoint(asio::ip::make_address("::1"), 0), ec);
    }
    return !ec;
}

RawServer::Talk says(std::string body) {
    return [body = std::move(body)](tcp::socket& socket) {
        read_head(socket);
        write_text(socket, http_response(200, body, "Connection: close\r\n"));
    };
}

} // namespace

TEST_CASE("wire: an address that refused is asked for again", "[net][client][dns]") {
    // A name that moved, a VPN that came up: the next try must not go to the old address for the
    // rest of its minute.
    const RawServer server(says("here"));
    Names names;
    names.addresses = {kAlsoHere}; // nothing listens there
    HttpsClient client({.resolver = names.resolver()});
    const auto url = std::format("http://api.test:{}/", server.port());
    const auto lost = fetched(client, {.url = url});
    REQUIRE_FALSE(lost.has_value());
    CHECK(lost.error().code == Code::connect);
    {
        const std::scoped_lock lock(names.mutex);
        names.addresses = {"127.0.0.1"};
    }
    const auto res = fetched(client, {.url = url});
    REQUIRE(res.has_value());
    CHECK(res->body == "here");
}

TEST_CASE("wire: the address that answered is dialled first the next time", "[net][client][dns]") {
    // With a dead IPv6 every new connection paid the 250 ms its first try is given.
    const std::string dead = has_ipv6() ? "::1" : "127.0.0.2";
    const RawServer second(says("second"));
    Names names;
    names.addresses = {dead, "127.0.0.1"};
    HttpsClient client({.resolver = names.resolver()});
    const auto url = std::format("http://api.test:{}/", second.port());
    CHECK(fetched(client, {.url = url}).value().body == "second"); // the first one refused
    const RawServer first(says("first"), dead, second.port());
    CHECK(fetched(client, {.url = url}).value().body == "second");
    CHECK(names.asked == 1);
}

TEST_CASE("wire: a connection and an address age while the machine sleeps",
          "[net][client][pool][dns]") {
    // A laptop opened in the morning: the server closed the idle connection hours ago, and the
    // steady clock did not see the night.
    const FakeServer server([](const Received&) { return Script{Send{http_response(200, "ok")}}; });
    Names names;
    names.addresses = {"127.0.0.1"};
    std::atomic<std::int64_t> hours{0};
    HttpsClient client({.resolver = names.resolver(),
                        .since_boot = [&] { return std::chrono::hours{hours.load()}; }});
    const auto url = std::format("http://api.test:{}/", server.port());
    asio::io_context ioc; // one for all: a connection serves the io_context it was opened on
    REQUIRE(run(ioc, client.request({.url = url})).has_value());
    REQUIRE(run(ioc, client.request({.url = url})).has_value());
    CHECK(client.stats().reused == 1);
    hours = 8;
    REQUIRE(run(ioc, client.request({.url = url})).has_value());
    CHECK(client.stats().reused == 1);
    CHECK(client.stats().connects == 2);
    CHECK(names.asked == 2);
}

// ---- an Esc at every step ------------------------------------------------------------------

namespace {

using Ask = std::function<asio::awaitable<Result>(HttpsClient&)>;

// `begun`: a cancel before it is between Asio and whoever starts the request.
asio::awaitable<Result> asked(const Ask* ask, HttpsClient* client, bool* begun) {
    *begun = true;
    co_return co_await (*ask)(*client);
}

asio::awaitable<Result> warmed(HttpsClient* client, std::string url) {
    auto done = co_await client->warm(std::move(url));
    if (!done) {
        co_return std::unexpected(std::move(done.error()));
    }
    co_return Response{.status = 200};
}

// What an exception says, "" for none.
std::string said(const std::exception_ptr& thrown) {
    try {
        if (thrown) {
            std::rethrow_exception(thrown);
        }
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

// Starts `ask` once per step it takes and cancels it there: between any two handlers of the
// io_context, from the first one it waits for. Each time it ends at once, with a value or
// Code::cancelled, and `client` still works.
void cancel_everywhere(const std::function<HttpsClient()>& make, const Ask& ask) {
    constexpr int kMostSteps = 500;
    for (int steps = 0; steps < kMostSteps; ++steps) {
        INFO("cancelled after " << steps << " steps");
        auto client = make();
        asio::io_context ioc;
        asio::cancellation_signal cancel;
        std::optional<Result> result;
        std::exception_ptr thrown;
        bool begun = false;
        bool over = false;
        asio::co_spawn(
            ioc,
            asked(&ask, &client, &begun),
            asio::bind_cancellation_slot(cancel.slot(), [&](std::exception_ptr e, Result r) {
                over = true;
                thrown = std::move(e);
                result.emplace(std::move(r));
            }));
        while (!begun) {
            REQUIRE(ioc.run_one_for(20s) == 1U);
        }
        for (int ran = 0; ran < steps && !over; ++ran) {
            REQUIRE(ioc.run_one_for(20s) == 1U);
        }
        const bool finished = over;
        if (!finished) {
            cancel.emit(asio::cancellation_type::terminal);
            const auto end = std::chrono::steady_clock::now() + 20s;
            while (!over && std::chrono::steady_clock::now() < end) {
                ioc.run_one_for(1s);
            }
        }
        CHECK(said(thrown).empty());
        REQUIRE(result.has_value());
        if (!thrown && !result->has_value()) {
            CHECK(result->error().code == Code::cancelled);
        }
        const auto again = run(ioc, ask(client));
        REQUIRE(again.has_value());
        CHECK(again->status == 200);
        if (finished) {
            return;
        }
    }
    FAIL("the request never finished by itself");
}

} // namespace

TEST_CASE("wire: an Esc at any step of a request is Code::cancelled, never an exception",
          "[net][client][cancel]") {
    const auto open_before = lol::test::open_descriptors(::getpid());
    const auto plain = [](const Received& r) {
        return r.target == "/moved" ? Script{Send{http_response(302, "", "Location: /\r\n")}}
                                    : Script{Send{chunked_head(200, "text/event-stream")},
                                             Send{chunk("data: a\n\n")},
                                             Send{chunk({})}};
    };
    const auto ca = TestCa::generate();
    const TempDir dir;
    const auto ca_file = ca.write_ca(dir.path());
    Names names;
    names.addresses = {"127.0.0.1"};
    SECTION("plain, by name, through a redirect") {
        const FakeServer server(plain);
        cancel_everywhere([&] { return HttpsClient({.resolver = names.resolver()}); },
                          [&](HttpsClient& client) {
                              return client.request(
                                  {.url = std::format("http://api.test:{}/moved", server.port())});
                          });
    }
    SECTION("streamed over TLS, a body to send") {
        const FakeServer server(plain, &ca);
        cancel_everywhere(
            [&] { return HttpsClient({.ca_file = ca_file}); },
            [&](HttpsClient& client) {
                return client.stream(
                    {.method = Method::post, .url = server.url(), .body = std::string(40'000, 'b')},
                    [](std::span<const char>) { return Next::more; });
            });
    }
    SECTION("over TLS through a proxy") {
        const auto elsewhere = TestCa::generate("DNS:api.example.com"); // here none is asked
        const TempDir its;
        const auto its_ca = elsewhere.write_ca(its.path());
        const FakeServer server(plain, &elsewhere);
        const FakeProxy proxy;
        cancel_everywhere(
            [&] {
                return HttpsClient({.proxy = {.https = proxy.url(), .http = {}, .no_proxy = {}},
                                    .ca_file = its_ca});
            },
            [&](HttpsClient& client) {
                return client.request({.url = server.url("/", "api.example.com")});
            });
    }
    SECTION("a pre-warm") {
        const FakeServer server(plain, &ca);
        cancel_everywhere([&] { return HttpsClient({.ca_file = ca_file}); },
                          [&](HttpsClient& client) { return warmed(&client, server.url()); });
    }
    CHECK(lol::test::open_descriptors(::getpid()) == open_before);
}

// ---- replies cut anywhere --------------------------------------------------------------------

namespace {

// What a caller sees of a reply.
struct Outcome {
    std::optional<Code> error;
    unsigned status = 0;
    std::string body{};

    friend bool operator==(const Outcome&, const Outcome&) = default;

    friend std::ostream& operator<<(std::ostream& out, const Outcome& o) {
        return out << (o.error ? to_string(*o.error) : "ok") << " " << o.status << " "
                   << o.body.size() << " bytes";
    }
};

Outcome outcome(const Result& result, std::string streamed_body = {}) {
    if (!result) {
        return {.error = result.error().code, .status = 0, .body = std::move(streamed_body)};
    }
    return {.error = std::nullopt, .status = result->status, .body = streamed_body + result->body};
}

// Serves one reply per connection, in the pieces the test cuts it into, then closes.
class CuttingServer {
public:
    CuttingServer()
        : server_([this](tcp::socket& socket) {
            read_head(socket);
            const auto [reply, cuts] = [this] {
                const std::scoped_lock lock(mutex_);
                return std::pair{reply_, cuts_};
            }();
            std::size_t at = 0;
            for (const auto cut : cuts) {
                write_text(socket, std::string_view(reply).substr(at, cut - at));
                at = cut;
                // Long enough for the client to have read the piece: two reads, not one.
                std::this_thread::sleep_for(500us);
            }
            write_text(socket, std::string_view(reply).substr(at));
        }) {}

    void serve(std::string reply) {
        const std::scoped_lock lock(mutex_);
        reply_ = std::move(reply);
    }

    // `cuts`: ascending offsets into the reply.
    Outcome request(HttpsClient& client, std::vector<std::size_t> cuts) {
        cut_at(std::move(cuts));
        return outcome(fetched(client, {.url = server_.url()}));
    }

    Outcome stream(HttpsClient& client, std::vector<std::size_t> cuts) {
        cut_at(std::move(cuts));
        std::string body;
        const auto result = streamed(client, {.url = server_.url()}, body);
        return outcome(result, std::move(body));
    }

private:
    void cut_at(std::vector<std::size_t> cuts) {
        const std::scoped_lock lock(mutex_);
        cuts_ = std::move(cuts);
    }

    std::mutex mutex_;
    std::string reply_;
    std::vector<std::size_t> cuts_;
    RawServer server_;
};

struct Reply {
    std::string_view name;
    std::string bytes;
    Outcome want;
};

std::vector<Reply> replies() {
    const std::string text = "{\"data\":[{\"id\":\"m\xC3\xA9\"}]}"; // é in two bytes
    const std::string packed = lol::test::gzip(text);
    const std::string twice = packed + lol::test::gzip("!");
    const auto head = [](std::string_view fields) {
        return std::format("HTTP/1.1 200 OK\r\n{}\r\n", fields);
    };
    const Outcome whole{.error = {}, .status = 200, .body = text};
    return {
        {"a length", http_response(200, text), whole},
        {"chunks with an extension and a trailer",
         head("Transfer-Encoding: chunked\r\n") +
             std::format("5;why=\"a;b\"\r\n{}\r\n{:X}\r\n{}\r\n0\r\nX-Sum: 1\r\n\r\n",
                         text.substr(0, 5),
                         text.size() - 5,
                         text.substr(5)),
         whole},
        {"a body the close ends", head("Connection: close\r\n") + text, whole},
        {"interim replies first",
         "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 103 Early Hints\r\nLink: </a>\r\n\r\n" +
             http_response(200, text),
         whole},
        {"gzip with a length", http_response(200, packed, "Content-Encoding: gzip\r\n"), whole},
        {"gzip of two members in chunks",
         head("Content-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n") +
             chunk(twice.substr(0, 11)) + chunk(twice.substr(11)) + chunk({}),
         {.error = {}, .status = 200, .body = text + "!"}},
        {"no body", "HTTP/1.1 204 No Content\r\nX: 1\r\n\r\n", {.error = {}, .status = 204}},
        {"an error with a reason",
         http_response(400, "bad"),
         {.error = {}, .status = 400, .body = "bad"}},
    };
}

// Every cut of `size` bytes in two, or `some` random ones.
std::vector<std::vector<std::size_t>>
cuts_of(std::size_t size, std::optional<int> some, std::mt19937& rng) {
    std::vector<std::vector<std::size_t>> out;
    if (!some) {
        for (std::size_t at = 1; at < size; ++at) {
            out.push_back({at});
        }
        return out;
    }
    std::uniform_int_distribution<std::size_t> anywhere(1, size - 1);
    for (int i = 0; i < *some; ++i) {
        std::vector<std::size_t> cuts{anywhere(rng), anywhere(rng), anywhere(rng)};
        std::ranges::sort(cuts);
        out.push_back(std::move(cuts));
    }
    return out;
}

void check_cuts(std::optional<int> some) {
    constexpr unsigned kSeed = 20261223;
    INFO("seed " << kSeed);
    std::mt19937 rng(kSeed);
    CuttingServer server;
    HttpsClient client;
    for (const auto& reply : replies()) {
        INFO(reply.name);
        server.serve(reply.bytes);
        REQUIRE(server.request(client, {}) == reply.want);
        for (const auto& cuts : cuts_of(reply.bytes.size(), some, rng)) {
            INFO("cut at " << cuts.front());
            CHECK(server.request(client, cuts) == reply.want);
            CHECK(server.stream(client, cuts) == reply.want);
        }
        // Ended early at any byte: an error or, once the body is whole, the reply. Never half of
        // it as if that were all.
        if (reply.name == "a body the close ends") {
            continue; // only its reader can tell
        }
        for (const auto& cuts : cuts_of(reply.bytes.size(), some, rng)) {
            INFO("ends at " << cuts.front());
            server.serve(reply.bytes.substr(0, cuts.front()));
            const auto got = server.request(client, {});
            if (reply.want.status == 200) {
                CHECK((got == reply.want || got.error == Code::closed));
            } else {
                CHECK((got.status == reply.want.status || got.error == Code::closed));
            }
        }
    }
}

} // namespace

TEST_CASE("wire: a reply does not depend on how its bytes were cut", "[net][client]") {
    check_cuts(12);
}

TEST_CASE("wire: a reply cut at every byte is the same reply", "[net][client][slow]") {
    check_cuts(std::nullopt);
}

// ---- the event stream against the specification -----------------------------------------------

namespace {

std::vector<lol::test::SseSpecEvent>
parsed(std::string_view text, std::mt19937& rng, std::size_t most) {
    lol::net::SseParser parser;
    std::vector<lol::test::SseSpecEvent> out;
    const auto take = [&](auto pull) {
        for (;;) {
            const auto next = pull();
            REQUIRE(next.has_value());
            const auto& event = *next;
            if (!event) {
                return;
            }
            out.push_back({.event = std::string(event->event),
                           .data = std::string(event->data),
                           .id = std::string(event->id)});
        }
    };
    for (std::size_t at = 0; at < text.size();) {
        // A buffer of its own, gone after the piece: a view kept too long is a use after free.
        const std::string piece(text.substr(at, 1 + (rng() % most)));
        at += piece.size();
        parser.feed(piece);
        take([&] { return parser.next(); });
    }
    take([&] { return parser.finish(); });
    return out;
}

// A stream made of what servers send and what they should not.
std::string made_up_stream(std::mt19937& rng) {
    static const std::vector<std::string> kPieces{
        "data: {\"a\":\"\xF0\x9F\x98\x80\"}",
        "data:",
        "data",
        "data:  two",
        "data: x:y",
        "Data: no",
        "event: ping",
        "event:",
        "id: 7",
        "id",
        std::string("id: 8\0", 6),
        ": keep-alive",
        ":",
        "retry: 10",
        "\xEF\xBB\xBF",
        "data: \xEF\xBB",
        " data: indented",
        "data: " + std::string(300, 'x'),
        "",
        "",
        "",
    };
    static const std::array<std::string, 5> kEnds{"\n", "\n", "\r\n", "\r", "\n\n"};
    const bool one_kind = rng() % 2 == 0;
    const std::string end = kEnds.at(rng() % kEnds.size());
    std::string out = rng() % 4 == 0 ? "\xEF\xBB\xBF" : "";
    for (auto lines = rng() % 24; lines > 0; --lines) {
        out += kPieces.at(rng() % kPieces.size());
        out += one_kind ? end : kEnds.at(rng() % kEnds.size());
    }
    out.resize(out.size() - (rng() % 3 == 0 ? rng() % (out.size() + 1) : 0));
    return out;
}

void check_streams(unsigned seed, int rounds) {
    INFO("seed " << seed);
    std::mt19937 rng(seed);
    for (int round = 0; round < rounds; ++round) {
        const auto text = made_up_stream(rng);
        const auto want = by_the_book(text);
        for (const std::size_t most : {std::size_t{1}, std::size_t{9}, std::size_t{4096}}) {
            const auto got = parsed(text, rng, most);
            if (got != want) {
                INFO("round " << round << ", pieces up to " << most << ": " << text);
                REQUIRE(got == want);
            }
        }
    }
    CHECK(rounds > 0);
}

} // namespace

TEST_CASE("wire: any event stream parses as the specification says", "[net][sse]") {
    check_streams(20261223, 2'000);
}

TEST_CASE("wire: a great many event streams parse as the specification says",
          "[net][sse][slow][nightly]") {
    for (unsigned seed = 1; seed <= 8; ++seed) {
        check_streams(seed, 12'000);
    }
}
