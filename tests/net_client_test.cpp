#include "lol/net/dial.hpp"
#include "lol/net/https_client.hpp"
#include "lol/net/sse.hpp"
#include "lol/os/fd.hpp"

#include "support/compress.hpp"
#include "support/net_fakes.hpp"
#include "support/temp_dir.hpp"
#include "support/tools_fakes.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace asio = boost::asio;
using namespace std::chrono_literals;
using lol::net::ClientOptions;
using lol::net::Code;
using lol::net::HttpsClient;
using lol::net::Method;
using lol::net::Next;
using lol::test::TempDir;
using lol::test::net::AwaitClose;
using lol::test::net::Call;
using lol::test::net::chunk;
using lol::test::net::chunked_head;
using lol::test::net::Close;
using lol::test::net::FakeProxy;
using lol::test::net::FakeResolver;
using lol::test::net::FakeServer;
using lol::test::net::http_response;
using lol::test::net::Pause;
using lol::test::net::Received;
using lol::test::net::run;
using lol::test::net::Script;
using lol::test::net::Send;
using lol::test::net::TestCa;

asio::awaitable<void>
fetch_and_count(HttpsClient* client, std::string url, std::string want, std::atomic<int>* good) {
    auto res = co_await client->request({.url = std::move(url)});
    if (res && res->body == want) {
        ++*good;
    }
}

Script ok(std::string_view body = "ok", std::string_view headers = {}) {
    return {Send{http_response(200, body, headers)}};
}

std::string read_fixture(std::string_view name) {
    const std::ifstream in(std::filesystem::path(LOL_SOURCE_DIR) / "tests" / "net_fixtures" / name,
                           std::ios::binary);
    REQUIRE(in.good());
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Runs `task` and cancels it once `when` has seen its moment; what the task ended with.
template <class T>
std::expected<T, lol::net::Error>
cancelled_run(asio::io_context& ioc,
              asio::awaitable<std::expected<T, lol::net::Error>> task,
              const std::function<void(std::function<void()>)>& when) {
    asio::cancellation_signal cancel;
    std::expected<T, lol::net::Error> result =
        std::unexpected(lol::net::make_error(Code::closed, "the handler did not run"));
    asio::co_spawn(ioc,
                   std::move(task),
                   asio::bind_cancellation_slot(cancel.slot(), [&](std::exception_ptr e, auto r) {
                       if (!e) {
                           result = std::move(r);
                       }
                   }));
    when([&] { asio::post(ioc, [&] { cancel.emit(asio::cancellation_type::terminal); }); });
    ioc.run();
    return result;
}

// Parses an SSE body into "event|data" strings.
std::vector<std::string> sse_events(std::string_view body) {
    lol::net::SseParser parser;
    std::vector<std::string> out;
    parser.feed(body);
    for (auto ev = parser.next(); ev; ev = parser.next()) {
        const auto& event = *ev;
        if (!event) {
            break;
        }
        out.push_back(std::format("{}|{}", event->event, event->data));
    }
    for (auto ev = parser.finish(); ev; ev = parser.finish()) {
        const auto& event = *ev;
        if (!event) {
            break;
        }
        out.push_back(std::format("{}|{}", event->event, event->data));
    }
    return out;
}

} // namespace

// ---- failure cases first ------------------------------------------------------------

TEST_CASE("client: a body cut short by the server is Code::closed", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{Send{"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nonly ten.."}, Close{}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::closed);
}

TEST_CASE("client: the server closing mid-chunk fails the stream", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{Send{chunked_head(200, "text/event-stream")},
                      Send{chunk("data: a\n\n")},
                      Send{"20\r\ndata: tru"},
                      Close{}};
    });
    asio::io_context ioc;
    HttpsClient client;
    std::string got;
    auto res = run(ioc, client.stream({.url = server.url()}, [&](std::span<const char> c) {
        got.append(c.data(), c.size());
        return Next::more;
    }));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::closed);
    CHECK(got.starts_with("data: a\n\n"));
}

TEST_CASE("client: a redirect loop stops at the limit", "[net][client]") {
    const FakeServer server([](const Received& r) {
        return Script{Send{http_response(302, "", std::format("Location: {}x\r\n", r.target))}};
    });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.max_redirects = 5});
    auto res = run(ioc, client.request({.url = server.url("/loop")}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::too_many_redirects);
    CHECK(server.requests().size() == 6);
}

TEST_CASE("client: the redirect-limit error never repeats a Location", "[net][client]") {
    std::atomic<std::uint16_t> port{0}; // read on the server's thread
    const FakeServer server([&](const Received&) {
        return Script{Send{http_response(
            302,
            "",
            std::format("Location: http://user:secret@127.0.0.1:{}/l?k=key\r\n", port.load()))}};
    });
    port = server.port();
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.max_redirects = 2});
    auto res = run(ioc, client.request({.url = server.url("/loop")}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::too_many_redirects);
    CHECK(res.error().message.find("secret") == std::string::npos);
    CHECK(res.error().message.find("key") == std::string::npos);
}

TEST_CASE("client: chunk framing that never ends is an error, not unbounded memory",
          "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{Send{chunked_head(200, "text/plain")},
                      Send{"5;" + std::string(std::size_t{100} << 10U, 'x')},
                      AwaitClose{}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url(), .idle_timeout = 10s}));
    REQUIRE_FALSE(res.has_value());
    // Beast rejects this extension itself (Code::protocol); framing it accepts but never
    // finishes hits the client's 64 KiB cap (Code::too_large). Either way, no endless growth.
    const Code code = res.error().code;
    CHECK((code == Code::protocol || code == Code::too_large));
}

TEST_CASE("client: an untrusted certificate is Code::tls with a fix", "[net][client][tls]") {
    const auto ca = TestCa::generate();
    const auto other = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = other.write_ca(dir.path())});
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(res.error().message.find("rejected") != std::string::npos);
    CHECK_FALSE(res.error().fix.empty());
}

TEST_CASE("client: certificates that changed on the disk are read again", "[net][client][tls]") {
    // Failure first: who added the missing CA to SSL_CERT_FILE while lol waited for its provider
    // had to end lol, as each try went by what the file had held at the start.
    const auto ca = TestCa::generate();
    const auto other = TestCa::generate();
    const FakeServer server([](const Received&) { return ok("ok", "Connection: close\r\n"); }, &ca);
    const TempDir dir;
    const auto holds = [](const std::filesystem::path& path) {
        std::ifstream in(path);
        return std::string{std::istreambuf_iterator<char>(in), {}};
    };
    const auto right = holds(ca.write_ca(dir.path()));
    const auto wrong = holds(other.write_ca(dir.path())) + "\n"; // of another size, too
    const auto file = dir.path() / "bundle.pem";
    const auto becomes = [&file](std::string_view text) { std::ofstream(file) << text; };
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = file.string()});
    const auto asks = [&] { return run(ioc, client.request({.url = server.url()})); };

    const auto gone = asks();
    REQUIRE_FALSE(gone.has_value());
    CHECK(gone.error().code == Code::trust);

    becomes(wrong);
    const auto refused = asks();
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == Code::tls);

    becomes(right);
    CHECK(asks().has_value());

    becomes("half wri"); // what was read before still holds
    CHECK(asks().has_value());
}

TEST_CASE("client: a CA that is taken away takes its sessions and connections along",
          "[net][client][tls]") {
    // Failure first: the next connection resumed a session from before, which shows no certificate,
    // and a resting one asked for none.
    const auto ca = TestCa::generate();
    const auto other = TestCa::generate();
    const bool rests = GENERATE(false, true);
    const bool in_use = GENERATE(false, true); // as the files change, and given back after it
    CAPTURE(rests, in_use);
    const std::string_view close = rests ? "" : "Connection: close\r\n";
    const FakeServer server([close](const Received&) { return ok("ok", std::string{close}); }, &ca);
    const FakeServer others([](const Received&) { return ok("ok", "Connection: close\r\n"); },
                            &other);
    const TempDir dir;
    const auto file = dir.path() / "bundle.pem";
    const auto becomes = [&file](const TestCa& trusted, std::string_view more = "") {
        std::ofstream(file) << trusted.ca_pem << more;
    };
    becomes(ca);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = file.string()});
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().tls_resumed == (rests ? 0 : 1)); // nothing changed: it is used
    auto open = std::optional(run(ioc, client.open({.url = server.url()})));
    REQUIRE(open->has_value());
    const auto give_back = [&] {
        CHECK(run(ioc, (*open)->read()).has_value());
        CHECK(run(ioc, (*open)->read()).has_value()); // its end
        open.reset();
    };
    if (!in_use) {
        give_back();
    }

    becomes(other, "\n"); // of another size, too
    // Reads the files again. Of another name, as a session is kept by the host's.
    REQUIRE(run(ioc, client.request({.url = others.url("/", "localhost")})).has_value());
    if (in_use) {
        give_back();
    }
    const auto refused = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == Code::tls);
}

TEST_CASE("client: a CA bundle that was replaced while it was read is not put in force",
          "[net][client][tls][concurrency]") {
    // Failure first: the slower of two loads, with the old bundle in its hands, stored it over the
    // new one, and its request went to a server that only the removed CA vouches for.
    const auto removed = TestCa::generate();
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &removed);
    const FakeServer others([](const Received&) { return ok(); }, &ca);
    const TempDir dir;
    const auto file = dir.path() / "bundle.pem";
    REQUIRE(::mkfifo(file.c_str(), 0600) == 0); // its reader is done when the writer says so
    HttpsClient client(ClientOptions{.ca_file = file.string()});
    auto slow = std::async(std::launch::async, [&] {
        asio::io_context ioc;
        return run(ioc, client.request({.url = server.url()}));
    });
    lol::os::Fd old;
    REQUIRE(lol::test::poll_until([&] { // there is a reader: it has seen how the files are
        old = lol::os::Fd{::open(file.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC)};
        return old.get() >= 0;
    }));
    REQUIRE(::write(old.get(), removed.ca_pem.data(), removed.ca_pem.size()) ==
            static_cast<ssize_t>(removed.ca_pem.size()));
    std::filesystem::rename(ca.write_ca(dir.path(), "new.pem"), file);
    asio::io_context ioc;
    CHECK(run(ioc, client.request({.url = others.url("/", "localhost")})).has_value());
    old.reset();
    const auto refused = slow.get();
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == Code::tls);
}

TEST_CASE("client: a trusted certificate for another host is rejected", "[net][client][tls]") {
    const auto ca = TestCa::generate("DNS:api.example.com");
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(res.error().message.find("rejected") != std::string::npos);
}

TEST_CASE("client: a missing ca_file fails loudly", "[net][client][tls]") {
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = "/nonexistent/ca.pem"});
    const FakeServer server([](const Received&) { return ok(); }, nullptr);
    auto plain = run(ioc, client.request({.url = server.url()}));
    CHECK(plain.has_value()); // http never touches TLS: lazy
    const auto ca = TestCa::generate();
    const FakeServer tls([](const Received&) { return ok(); }, &ca);
    auto res = run(ioc, client.request({.url = tls.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::trust);
    CHECK(res.error().message.find("/nonexistent/ca.pem") != std::string::npos);
}

TEST_CASE("client: connection refused is Code::connect", "[net][client]") {
    std::uint16_t port = 0;
    {
        asio::io_context probe;
        const asio::ip::tcp::acceptor acceptor(probe, {asio::ip::make_address("127.0.0.1"), 0});
        port = acceptor.local_endpoint().port();
    } // closed: nothing listens there now
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = std::format("http://127.0.0.1:{}/", port)}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::connect);
}

TEST_CASE("client: a bad URL fails before any I/O", "[net][client]") {
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = "gopher://x"}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::bad_url);
    CHECK(client.stats().connects == 0);
}

TEST_CASE("client: no bytes for the idle timeout is Code::timeout", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{
            Send{chunked_head(200, "text/event-stream")}, Send{chunk("data: 1\n\n")}, Pause{2s}};
    });
    asio::io_context ioc;
    HttpsClient client;
    const auto start = std::chrono::steady_clock::now();
    auto res = run(ioc,
                   client.stream({.url = server.url(), .idle_timeout = 150ms},
                                 [](std::span<const char>) { return Next::more; }));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::timeout);
    CHECK(std::chrono::steady_clock::now() - start < 1500ms);
}

TEST_CASE("client: the first byte may take longer than the idle limit, later bytes may not",
          "[net][client]") {
    // Silent before the head (a gateway waiting on its upstream), silent before the body (a model
    // loading), then a byte: both arrive past the idle limit and within the first-byte limit.
    for (const bool head_first : {false, true}) {
        INFO(head_first);
        const FakeServer server([head_first](const Received&) {
            Script script;
            if (head_first) {
                script.emplace_back(Send{chunked_head(200, "text/event-stream")});
            }
            script.emplace_back(Pause{400ms});
            if (!head_first) {
                script.emplace_back(Send{chunked_head(200, "text/event-stream")});
            }
            script.emplace_back(Send{chunk("data: 1\n\n")});
            script.emplace_back(Pause{400ms});
            script.emplace_back(Send{chunk("data: 2\n\n")});
            return script;
        });
        asio::io_context ioc;
        HttpsClient client;
        std::string got;
        auto res = run(
            ioc,
            client.stream({.url = server.url(), .idle_timeout = 150ms, .first_byte_timeout = 5s},
                          [&](std::span<const char> bytes) {
                              got.append(bytes.data(), bytes.size());
                              return Next::more;
                          }));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::timeout); // the second wait is an idle one
        CHECK(got == "data: 1\n\n");
    }
}

TEST_CASE("client: an upload that keeps moving is not an idle timeout", "[net][client][slow]") {
    // The peer takes the request in pieces, more slowly in all than the idle limit.
    asio::io_context peer_ioc;
    asio::ip::tcp::acceptor acceptor(peer_ioc, {asio::ip::make_address("127.0.0.1"), 0});
    acceptor.set_option(asio::socket_base::receive_buffer_size(256 * 1024));
    constexpr std::size_t kPiece = std::size_t{512} << 10U;
    constexpr std::size_t kBody = 20 * kPiece; // more than the sockets buffer
    const std::jthread peer([&] {
        auto socket = acceptor.accept();
        std::vector<char> piece(kPiece);
        boost::system::error_code ec;
        for (std::size_t got = 0; got < kBody && !ec;) {
            std::this_thread::sleep_for(120ms); // the slow uplink itself, not a wait for a state
            got += asio::read(socket, asio::buffer(piece), ec);
        }
        asio::write(socket, asio::buffer(http_response(200, "ok")), ec);
        while (!ec) { // to the client's close: closing with bytes unread would reset the answer
            (void)socket.read_some(asio::buffer(piece), ec);
        }
    });
    asio::io_context ioc;
    HttpsClient client;
    const auto url = std::format("http://127.0.0.1:{}/", acceptor.local_endpoint().port());
    auto res = run(ioc,
                   client.request({.method = Method::post,
                                   .url = url,
                                   .body = std::string(kBody, 'x'),
                                   .idle_timeout = 1s}));
    REQUIRE(res.has_value());
    CHECK(res->body == "ok");
}

TEST_CASE("client: an error says whether the whole request had been sent", "[net][client]") {
    asio::io_context ioc;
    HttpsClient client;
    SECTION("cancelled while the server thinks: sent") {
        std::function<void()> cancel;
        const FakeServer server(
            [&](const Received&) { return Script{Call{[&] { cancel(); }}, AwaitClose{}}; });
        auto res = cancelled_run<lol::net::Response>(
            ioc,
            client.request({.method = Method::post, .url = server.url(), .body = "{}"}),
            [&](std::function<void()> now) { cancel = std::move(now); });
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::cancelled);
        CHECK(res.error().sent);
    }
    SECTION("cancelled in the lookup: not sent") {
        FakeResolver dns({{"stalled.test", "127.0.0.1"}});
        dns.hold("stalled.test");
        HttpsClient lookup(ClientOptions{.resolver = dns.resolver()});
        std::jthread waiter;
        auto res = cancelled_run<lol::net::Response>(
            ioc,
            lookup.request({.method = Method::post, .url = "http://stalled.test/", .body = "{}"}),
            [&](std::function<void()> now) {
                waiter = std::jthread([&dns, now = std::move(now)] {
                    dns.wait_for_calls("stalled.test", 1);
                    now();
                });
            });
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::cancelled);
        CHECK_FALSE(res.error().sent);
    }
    SECTION("the server closing without an answer: sent") {
        const FakeServer server([](const Received&) { return Script{Close{}}; });
        auto res =
            run(ioc, client.request({.method = Method::post, .url = server.url(), .body = "{}"}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().sent);
    }
    SECTION("a body cut short: sent") {
        const FakeServer server([](const Received&) {
            return Script{Send{"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc"}, Close{}};
        });
        auto res = run(ioc, client.stream({.url = server.url()}, [](auto) { return Next::more; }));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().sent);
    }
    SECTION("the page a POST was sent on to cannot be reached: sent") {
        const FakeServer server([](const Received&) {
            return Script{Send{http_response(303, "", "Location: /done\r\nConnection: close\r\n")}};
        });
        const auto lookups = std::make_shared<std::atomic<int>>(0);
        HttpsClient once(ClientOptions{.resolver = [lookups](const std::string&, std::uint16_t)
                                           -> std::expected<std::vector<std::string>, std::string> {
                                           if (lookups->fetch_add(1) > 0) {
                                               return std::unexpected("no such host");
                                           }
                                           return std::vector<std::string>{"127.0.0.1"};
                                       },
                                       .dns_ttl = 0ms});
        const auto url = std::format("http://once.test:{}/", server.port());
        auto res = run(ioc, once.request({.method = Method::post, .url = url, .body = "{}"}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::resolve);
        CHECK(res.error().fix == "check the host's name in the url, and this machine's DNS");
        CHECK(res.error().sent);
    }
    SECTION("nobody listening: not sent") {
        std::uint16_t port = 0;
        {
            const FakeServer gone([](const Received&) { return ok(); });
            port = gone.port();
        }
        auto res = run(ioc, client.request({.url = std::format("http://127.0.0.1:{}/", port)}));
        REQUIRE_FALSE(res.has_value());
        CHECK_FALSE(res.error().sent);
    }
}

TEST_CASE("client: a server neither the directory nor the bundle vouches for is refused",
          "[net][client][tls]") {
    const TempDir dir;
    const auto ca = TestCa::generate();
    const auto other = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = other.write_ca(dir.path()),
                                     .ca_dir = other.write_hashed(dir.path())});
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(client.stats().connects == 2); // the directory's no, then the bundle's
    CHECK(server.requests().empty());
}

TEST_CASE("client: a compressed body that is broken or too large is an error", "[net][client]") {
    std::string packed = lol::test::gzip(std::string(5000, 'x'));
    asio::io_context ioc;
    SECTION("cut short") {
        packed.resize(packed.size() - 4);
        const FakeServer server(
            [&](const Received&) { return ok(packed, "Content-Encoding: gzip\r\n"); });
        HttpsClient client;
        auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::protocol);
        CHECK(res.error().message == "gzip body cut short");
    }
    SECTION("over the cap once decoded") {
        const FakeServer server(
            [&](const Received&) { return ok(packed, "Content-Encoding: gzip\r\n"); });
        HttpsClient client(ClientOptions{.max_body = 4999});
        auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::too_large);
    }
    SECTION("over the cap on the wire, in bytes after the gzip data") {
        packed += std::string(5000, 'z');
        const FakeServer server(
            [&](const Received&) { return ok(packed, "Content-Encoding: gzip\r\n"); });
        HttpsClient client(ClientOptions{.max_body = 5000});
        auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::too_large);
    }
    SECTION("two layers, named on a line each") {
        const FakeServer server([&](const Received&) {
            return ok(lol::test::gzip(packed),
                      "Content-Encoding: gzip\r\nContent-Encoding: gzip\r\n");
        });
        HttpsClient client;
        auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::protocol);
    }
    SECTION("a coding nobody asked for") {
        const FakeServer server(
            [](const Received&) { return ok("x", "Content-Encoding: br\r\n"); });
        HttpsClient client;
        auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::protocol);
    }
}

TEST_CASE("client: a header value with a line break is refused and named", "[net][client]") {
    const FakeServer server([](const Received&) { return ok(); });
    asio::io_context ioc;
    HttpsClient client;
    auto res =
        run(ioc,
            client.request({.url = server.url(),
                            .headers = {{.name = "x-api-key", .value = "sk-1\nx-evil: 1"}}}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::bad_url);
    CHECK(res.error().message.contains("x-api-key"));
    CHECK_FALSE(res.error().message.contains("sk-1"));
    CHECK(server.requests().empty());
}

TEST_CASE("client: a header name that is no name is refused, and only its start is shown",
          "[net][client]") {
    const FakeServer server([](const Received&) { return ok(); });
    const std::string name = GENERATE("X-Key: sk-1", "X-Key sk-1", "X-Key\r\nX-Evil", " X-Key", "");
    INFO(name);
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(
        ioc, client.request({.url = server.url(), .headers = {{.name = name, .value = "sk-2"}}}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::bad_url);
    CHECK_FALSE(res.error().message.contains("sk-"));
    CHECK_FALSE(res.error().message.contains('\n'));
    CHECK(server.requests().empty());
}

TEST_CASE("client: a non-GET is never redirected to another origin", "[net][client]") {
    FakeServer target([](const Received&) { return ok("moved"); });
    const FakeServer server([&](const Received&) {
        return Script{
            Send{http_response(307, "", std::format("Location: {}\r\n", target.url("/x")))}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res =
        run(ioc, client.request({.method = Method::post, .url = server.url(), .body = "{}"}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::redirect_refused);
    CHECK(res.error().sent);                           // to the first server
    CHECK_FALSE(res.error().fix.contains("base_url")); // no setting of lol's has that name
    CHECK(target.requests().empty());
}

TEST_CASE("client: a GET with a body is never redirected to another origin", "[net][client]") {
    FakeServer target([](const Received&) { return ok("moved"); });
    const FakeServer server([&](const Received&) {
        return Script{
            Send{http_response(307, "", std::format("Location: {}\r\n", target.url("/x")))}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url(), .body = "private"}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::redirect_refused);
    CHECK(target.requests().empty());
}

TEST_CASE("client: an error never repeats the request's query", "[net][client]") {
    const FakeServer server([](const Received&) { return Script{Close{}}; });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url("/v1/models?key=secret")}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::closed);
    CHECK(res.error().message.find("/v1/models") != std::string::npos);
    CHECK(res.error().message.find("secret") == std::string::npos);
}

TEST_CASE("client: a peer looping on 1xx heads is a protocol error", "[net][client]") {
    const FakeServer server([](const Received&) {
        Script script;
        for (int i = 0; i < 9; ++i) {
            script.emplace_back(Send{"HTTP/1.1 103 Early Hints\r\n\r\n"});
        }
        script.emplace_back(Send{http_response(200, "late")});
        return script;
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::protocol);
}

TEST_CASE("client: a proxy refusing CONNECT is Code::proxy", "[net][client][proxy]") {
    const FakeProxy proxy(407);
    const auto ca = TestCa::generate("DNS:api.example.com");
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.proxy = {.https = proxy.url(), .http = {}, .no_proxy = {}},
                                     .ca_file = ca.write_ca(dir.path())});
    auto res = run(ioc, client.request({.url = server.url("/", "api.example.com")}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::proxy);
    CHECK(res.error().message.find("407") != std::string::npos);
    CHECK_FALSE(res.error().fix.empty());
}

// ---- behaviour --------------------------------------------------------------------

TEST_CASE("client: GET with Content-Length, default and custom headers", "[net][client]") {
    const FakeServer server([](const Received&) { return ok("hello", "X-Thing: 1\r\n"); });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc,
                   client.request({.url = server.url("/a?b=c"),
                                   .headers = {{.name = "Authorization", .value = "Bearer t"}}}));
    REQUIRE(res.has_value());
    CHECK(res->status == 200);
    CHECK(res->body == "hello");
    CHECK(res->header("x-thing") == "1");
    CHECK(res->url == server.url("/a?b=c"));
    const auto req = server.requests().at(0);
    CHECK(req.method == "GET");
    CHECK(req.target == "/a?b=c");
    CHECK(req.header("Host") == std::format("127.0.0.1:{}", server.port()));
    CHECK(req.header("User-Agent").value_or("").starts_with("lol/"));
    CHECK(req.header("Authorization") == "Bearer t");
}

TEST_CASE("client: POST sends the body with Content-Length", "[net][client]") {
    const FakeServer server([](const Received& r) { return ok(r.body); });
    asio::io_context ioc;
    HttpsClient client;
    auto res =
        run(ioc,
            client.request({.method = Method::post,
                            .url = server.url(),
                            .headers = {{.name = "Content-Type", .value = "application/json"}},
                            .body = R"({"model":"m"})"}));
    REQUIRE(res.has_value());
    CHECK(res->body == R"({"model":"m"})");
    CHECK(server.requests().at(0).header("Content-Length") == "13");
}

TEST_CASE("client: a long body arrives whole, over TCP and TLS", "[net][client][tls]") {
    const TempDir dir;
    const auto ca = TestCa::generate();
    const bool tls = GENERATE(false, true);
    // Around the first write, which holds the head and the body's start, and far past it.
    const std::size_t size = GENERATE(16'000UZ, 16'384UZ, 900'000UZ);
    std::string body;
    body.reserve(size);
    while (body.size() < size) {
        body += static_cast<char>('a' + (body.size() * 7 % 26));
    }
    const FakeServer server([](const Received&) { return ok(); }, tls ? &ca : nullptr);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
    auto res =
        run(ioc, client.request({.method = Method::post, .url = server.url(), .body = body}));
    REQUIRE(res.has_value());
    REQUIRE(server.requests().size() == 1);
    CHECK(server.requests().at(0).body == body);
}

TEST_CASE("client: the client alone frames the body; a caller's header replaces a default",
          "[net][client]") {
    const FakeServer server([](const Received&) { return ok(); });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc,
                   client.request({.method = Method::post,
                                   .url = server.url(),
                                   .headers = {{.name = "content-length", .value = "99"},
                                               {.name = "Transfer-Encoding", .value = "chunked"},
                                               {.name = "user-agent", .value = "me"},
                                               {.name = "X-Twice", .value = "1"},
                                               {.name = "x-twice", .value = "2"}},
                                   .body = "abc"}));
    REQUIRE(res.has_value());
    const auto got = server.requests().at(0);
    CHECK(got.body == "abc");
    CHECK(got.header("Content-Length") == "3");
    CHECK_FALSE(got.header("Transfer-Encoding").has_value());
    const auto named = [&](std::string_view name) {
        return std::ranges::count_if(
            got.headers, [&](const auto& h) { return boost::beast::iequals(h.first, name); });
    };
    CHECK(got.header("User-Agent") == "me");
    CHECK(named("User-Agent") == 1);
    CHECK(got.header("X-Twice") == "2");
    CHECK(named("X-Twice") == 1);
}

TEST_CASE("client: request() asks for gzip and gives the decoded body", "[net][client]") {
    const std::string list(20'000, 'm');
    const auto packed = lol::test::gzip(list);
    const FakeServer server([&](const Received& r) {
        return r.header("Accept-Encoding") == "gzip" ? ok(packed, "Content-Encoding: gzip\r\n")
                                                     : ok(list);
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE(res.has_value());
    CHECK(server.requests().at(0).header("Accept-Encoding") == "gzip");
    CHECK(res->body == list);
    // They describe the bytes on the wire, not this body.
    CHECK_FALSE(res->header("Content-Encoding").has_value());
    CHECK_FALSE(res->header("Content-Length").has_value());

    // A caller that names its own codings decodes them itself.
    auto raw = run(ioc,
                   client.request({.url = server.url(),
                                   .headers = {{.name = "accept-encoding", .value = "gzip"}}}));
    REQUIRE(raw.has_value());
    CHECK(raw->body == packed);
    CHECK(raw->header("Content-Encoding") == "gzip");

    // A stream is never asked for compressed: its events would arrive late.
    auto streamed = run(ioc, client.stream({.url = server.url()}, [](auto) { return Next::more; }));
    REQUIRE(streamed.has_value());
    CHECK_FALSE(server.requests().at(2).header("Accept-Encoding").has_value());
}

TEST_CASE("client: chunked bodies are reassembled", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{Send{chunked_head(200, "text/plain")},
                      Send{chunk("ab")},
                      Pause{5ms},
                      Send{chunk("cd") + chunk("e")},
                      Send{chunk({})}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE(res.has_value());
    CHECK(res->body == "abcde");
}

TEST_CASE("client: request() caps the body at max_body", "[net][client]") {
    const FakeServer server([](const Received&) { return ok(std::string(100, 'x')); });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.max_body = 10});
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::too_large);
}

TEST_CASE("client: HEAD reads no body", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{
            Send{"HTTP/1.1 200 OK\r\nContent-Length: 42\r\nContent-Encoding: gzip\r\n\r\n"}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.method = Method::head, .url = server.url()}));
    REQUIRE(res.has_value());
    CHECK(res->body.empty());
    CHECK(res->header("content-length") == "42"); // both describe what a GET would bring
    CHECK(res->header("content-encoding") == "gzip");
}

TEST_CASE("client: a response that cannot have a body is not decoded", "[net][client]") {
    struct Case {
        Method method;
        unsigned status;
    };

    const auto c = GENERATE(Case{.method = Method::head, .status = 200},
                            Case{.method = Method::get, .status = 204},
                            Case{.method = Method::get, .status = 304});
    INFO(c.status);
    const FakeServer server([&](const Received&) {
        return Script{Send{
            std::format("HTTP/1.1 {} X\r\nContent-Encoding: br\r\nETag: \"1\"\r\n\r\n", c.status)}};
    });
    asio::io_context ioc;
    HttpsClient client;
    for (int i = 0; i < 2; ++i) {
        auto res = run(ioc, client.request({.method = c.method, .url = server.url()}));
        REQUIRE(res.has_value());
        CHECK(res->status == c.status);
        CHECK(res->header("content-encoding") == "br"); // of what a GET would bring
    }
    CHECK(client.stats().connects == 1); // the connection is as good as after a body
}

TEST_CASE("client: sequential requests reuse one keep-alive connection", "[net][client][pool]") {
    const FakeServer server([](const Received&) { return ok(); });
    asio::io_context ioc;
    HttpsClient client;
    for (int i = 0; i < 3; ++i) {
        REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    }
    CHECK(client.stats().connects == 1);
    CHECK(client.stats().reused == 2);
    CHECK(server.connections() == 1);
}

TEST_CASE("client: idle connections expire from the pool", "[net][client][pool]") {
    const FakeServer server([](const Received&) { return ok(); });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.pool_idle_timeout = 1ms, .pool_idle_most = 1ms});
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    std::this_thread::sleep_for(5ms);
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().connects == 2);
    CHECK(client.stats().reused == 0);
}

namespace {

// Keeps the client's only io thread busy from the moment its read waits until the reply is there
// and the read's deadline has passed. Then both are ready at once: the read succeeds, and its
// timeout handler is still queued behind it.
struct Busy {
    std::chrono::milliseconds idle_timeout;
    std::promise<void> started;
    std::promise<void> sent;

    // On the client's thread; `hops` lets handlers that are already queued run first.
    void block(asio::io_context& ioc, int hops) {
        if (hops > 0) {
            asio::post(ioc, [this, &ioc, hops] { block(ioc, hops - 1); });
            return;
        }
        const auto deadline = std::chrono::steady_clock::now() + idle_timeout;
        started.set_value();
        sent.get_future().wait();
        std::this_thread::sleep_until(deadline + 20ms);
    }
};

} // namespace

TEST_CASE("client: a connection whose response ended past its deadline is not pooled",
          "[net][client][pool][concurrency]") {
    asio::io_context ioc;
    Busy busy{.idle_timeout = 2s, .started = {}, .sent = {}};
    const Call wait{[&] { busy.started.get_future().wait(); }};
    const Call sent{[&] { busy.sent.set_value(); }};
    const FakeServer server([&](const Received& r) -> Script {
        if (r.target == "/head") {
            asio::post(ioc,
                       [&] { busy.block(ioc, 8); }); // the request is written: let its read start
            return {wait, Send{http_response(200, "ok")}, sent};
        }
        if (r.target == "/body") {
            return {Send{"HTTP/1.1 200 X\r\nContent-Length: 2\r\n\r\n"}, wait, Send{"ok"}, sent};
        }
        return ok();
    });
    HttpsClient client;
    SECTION("the head") {
        const auto late = run(
            ioc, client.request({.url = server.url("/head"), .idle_timeout = busy.idle_timeout}));
        REQUIRE(late.has_value());
        CHECK(late->body == "ok");
    }
    SECTION("the body") {
        auto stream =
            run(ioc, client.open({.url = server.url("/body"), .idle_timeout = busy.idle_timeout}));
        REQUIRE(stream.has_value());
        asio::post(ioc, [&] { busy.block(ioc, 8); }); // run() starts the read before the last hop
        const auto body = run(ioc, stream->read());
        REQUIRE(body.has_value());
        CHECK(std::string_view(body->data(), body->size()) == "ok");
        REQUIRE(run(ioc, stream->read()).has_value()); // the end
    }
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().connects == 2);
    CHECK(client.stats().reused == 0);
}

TEST_CASE("client: a pooled connection the server closed is replaced", "[net][client][pool]") {
    const FakeServer server(
        [](const Received&) { return Script{Send{http_response(200, "ok")}, Close{}}; });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    std::this_thread::sleep_for(20ms); // let the FIN arrive
    auto second = run(ioc, client.request({.url = server.url()}));
    REQUIRE(second.has_value());
    CHECK(second->body == "ok");
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: a GET the pooled connection drops unanswered is retried once",
          "[net][client][pool]") {
    std::atomic<int> seen{0};
    const FakeServer server([&](const Received&) {
        // The second request arrives on the pooled connection: close it unanswered.
        return ++seen == 2 ? Script{Close{}} : ok("fresh");
    });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    auto second = run(ioc, client.request({.url = server.url()}));
    REQUIRE(second.has_value());
    CHECK(second->body == "fresh");
    CHECK(server.requests().size() == 3);
    CHECK(client.stats().reused == 1);
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: a POST the pooled connection drops is never sent twice", "[net][client][pool]") {
    std::atomic<int> seen{0};
    const FakeServer server(
        [&](const Received&) { return ++seen == 2 ? Script{Close{}} : ok("fresh"); });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    auto post =
        run(ioc, client.request({.method = Method::post, .url = server.url(), .body = "$"}));
    REQUIRE_FALSE(post.has_value());
    CHECK(post.error().code == Code::closed);
    CHECK(server.requests().size() == 2);
}

TEST_CASE("client: a POST that opts in is replayed once when a pooled connection drops it",
          "[net][client][pool]") {
    std::atomic<int> seen{0};
    // A server that resets connections it considers idle: the POST on the pooled one dies.
    const FakeServer server(
        [&](const Received&) { return ++seen == 2 ? Script{Close{}} : ok("fresh"); });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    auto post = run(
        ioc,
        client.request(
            {.method = Method::post, .url = server.url(), .body = "$", .replay_unanswered = true}));
    REQUIRE(post.has_value());
    CHECK(post->body == "fresh");
    const auto seen_requests = server.requests();
    REQUIRE(seen_requests.size() == 3);
    for (std::size_t i = 1; i < 3; ++i) { // both attempts: the same method and body
        CHECK(seen_requests[i].method == "POST");
        CHECK(seen_requests[i].body == "$");
    }
    CHECK(client.stats().reused == 1);
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: a POST dropped on a fresh connection is never replayed", "[net][client][pool]") {
    const FakeServer server([](const Received&) { return Script{Close{}}; });
    asio::io_context ioc;
    HttpsClient client;
    auto post = run(
        ioc,
        client.request(
            {.method = Method::post, .url = server.url(), .body = "$", .replay_unanswered = true}));
    REQUIRE_FALSE(post.has_value());
    CHECK(server.requests().size() == 1); // a cold pool: no stale socket to blame
}

TEST_CASE("client: a replayed POST is sent at most twice", "[net][client][pool]") {
    std::atomic<int> seen{0};
    const FakeServer server(
        [&](const Received&) { return ++seen == 1 ? ok("first") : Script{Close{}}; });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    auto post = run(
        ioc,
        client.request(
            {.method = Method::post, .url = server.url(), .body = "$", .replay_unanswered = true}));
    REQUIRE_FALSE(post.has_value()); // the fresh connection drops it too: no third send
    CHECK(server.requests().size() == 3);
}

TEST_CASE("client: the pool keeps idle sockets 20 s by default", "[net][client][pool]") {
    CHECK(ClientOptions{}.pool_idle_timeout == std::chrono::seconds{20});
}

TEST_CASE("client: a PUT answered only by a 1xx before the close is not replayed",
          "[net][client][pool]") {
    std::atomic<int> seen{0};
    const FakeServer server([&](const Received&) {
        if (++seen == 2) {
            return Script{Send{"HTTP/1.1 103 Early Hints\r\n\r\n"}, Close{}};
        }
        return ok("fresh");
    });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    auto put = run(ioc, client.request({.method = Method::put, .url = server.url(), .body = "$"}));
    REQUIRE_FALSE(put.has_value());
    CHECK(put.error().code == Code::closed);
    CHECK(server.requests().size() == 2);
}

TEST_CASE("client: a 101 connection never goes back to the pool", "[net][client][pool]") {
    std::atomic<int> seen{0};
    const FakeServer server([&](const Received&) {
        if (++seen == 1) {
            return Script{Send{"HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\n"
                               "Upgrade: x\r\n\r\n"}};
        }
        return ok("http");
    });
    asio::io_context ioc;
    HttpsClient client;
    auto upgraded = run(ioc, client.request({.url = server.url()}));
    REQUIRE(upgraded.has_value());
    CHECK(upgraded->status == 101);
    auto next = run(ioc, client.request({.url = server.url()}));
    REQUIRE(next.has_value());
    CHECK(next->body == "http");
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: a client may outlive the io_context of its pooled sockets",
          "[net][client][pool]") {
    const FakeServer server([](const Received&) { return ok(); });
    HttpsClient client;
    {
        asio::io_context first;
        REQUIRE(run(first, client.request({.url = server.url()})).has_value());
    } // its pooled socket is closed by the context's shutdown, not later through dead services
    asio::io_context second;
    REQUIRE(run(second, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().connects == 2);
    CHECK(client.stats().reused == 0);
}

TEST_CASE("client: concurrent lookups of one host share one getaddrinfo",
          "[net][client][concurrency]") {
    const FakeServer server([](const Received&) { return ok(); });
    asio::io_context ioc;
    HttpsClient client;
    std::atomic<int> done{0};
    for (int i = 0; i < 8; ++i) {
        asio::co_spawn(ioc,
                       client.request({.url = server.url("/", "localhost")}),
                       [&](std::exception_ptr e, auto res) {
                           REQUIRE_FALSE(e);
                           CHECK(res.has_value());
                           ++done;
                       });
    }
    ioc.run();
    CHECK(done == 8);
    CHECK(client.stats().dns_lookups == 1);
}

TEST_CASE("client: a stalled DNS lookup is Code::timeout and holds up no other host",
          "[net][client][dns]") {
    const FakeServer server([](const Received&) { return ok("fast"); });
    FakeResolver dns({{"slow.test", "127.0.0.1"}, {"fast.test", "127.0.0.1"}});
    dns.hold("slow.test");
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.resolver = dns.resolver(), .connect_timeout = 100ms});
    const auto started = std::chrono::steady_clock::now();
    auto slow = run(ioc, client.request({.url = server.url("/", "slow.test")}));
    REQUIRE_FALSE(slow.has_value());
    CHECK(slow.error().code == Code::timeout);
    CHECK(std::chrono::steady_clock::now() - started < 2s); // 20× the timeout, not stuck on it
    // slow.test is still held: fast.test resolves on a lookup thread of its own.
    auto fast = run(ioc, client.request({.url = server.url("/", "fast.test")}));
    REQUIRE(fast.has_value());
    CHECK(fast->body == "fast");
}

TEST_CASE("client: destroying a client never waits for a stalled lookup", "[net][client][dns]") {
    FakeResolver dns({{"slow.test", "127.0.0.1"}});
    dns.hold("slow.test");
    auto client = std::make_unique<HttpsClient>(
        ClientOptions{.resolver = dns.resolver(), .connect_timeout = 50ms});
    asio::io_context ioc;
    auto res = run(ioc, client->request({.url = "http://slow.test:9/"}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::timeout);
    CHECK(dns.calls("slow.test") == 1); // the lookup is in the hold, not finished
    // Destroyed on another thread with a bounded wait: if teardown ever joined the held
    // lookup again, the test fails instead of hanging, and the release below unblocks it.
    auto destroyed = std::async(std::launch::async, [&] { client.reset(); });
    const bool prompt = destroyed.wait_for(500ms) == std::future_status::ready;
    dns.release();
    destroyed.wait();
    CHECK(prompt);
}

TEST_CASE("client: an address is never looked up", "[net][client][dns]") {
    const FakeServer server([](const Received&) { return ok(); });
    const FakeResolver dns({{"127.0.0.1", "127.0.0.1"}});
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.resolver = dns.resolver()});
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(dns.calls("127.0.0.1") == 0);
    CHECK(client.stats().dns_lookups == 0);
}

TEST_CASE("client: a name lookup's answer is noticed at most a tenth late", "[net][client][dns]") {
    using lol::net::detail::lookup_pause;
    CHECK(lookup_pause(0ms) == 1ms);
    CHECK(lookup_pause(14ms) == 1ms); // doubling from 1 ms would sleep 8 ms here
    CHECK(lookup_pause(50ms) == 5ms);
    CHECK(lookup_pause(5s) == 20ms);
}

TEST_CASE("client: a throwing resolver is Code::resolve, not a crash", "[net][client][dns]") {
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.resolver = [](const std::string&, std::uint16_t)
                                         -> std::expected<std::vector<std::string>, std::string> {
        throw std::runtime_error("resolver bug");
    }});
    auto res = run(ioc, client.request({.url = "http://boom.test:9/"}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::resolve);
    CHECK(res.error().message.find("resolver bug") != std::string::npos);
}

TEST_CASE("client: a lookup that fails to start leaks no permit", "[net][client][dns]") {
    // Copying this resolver into the lookup thread throws, before any thread starts.
    struct ThrowOnCopy {
        ThrowOnCopy() = default;

        ThrowOnCopy(const ThrowOnCopy& /*other*/) { throw std::runtime_error("no copies"); }

        ThrowOnCopy(ThrowOnCopy&&) noexcept = default;
        ThrowOnCopy& operator=(const ThrowOnCopy&) = delete;
        ThrowOnCopy& operator=(ThrowOnCopy&&) = delete;
        ~ThrowOnCopy() = default;

        std::expected<std::vector<std::string>, std::string> operator()(const std::string&,
                                                                        std::uint16_t) const {
            return std::vector<std::string>{"127.0.0.1"};
        }
    };

    asio::io_context ioc;
    {
        HttpsClient broken(ClientOptions{.resolver = ThrowOnCopy{}});
        for (int i = 0; i < 40; ++i) { // more than the 32 permits
            auto res = run(ioc, broken.request({.url = std::format("http://h{}.test:9/", i)}));
            REQUIRE_FALSE(res.has_value());
            CHECK(res.error().code == Code::resolve);
        }
    }
    const FakeServer server([](const Received&) { return ok(); });
    FakeResolver dns({{"fine.test", "127.0.0.1"}});
    HttpsClient client(ClientOptions{.resolver = dns.resolver()});
    auto res = run(ioc, client.request({.url = server.url("/", "fine.test")}));
    REQUIRE(res.has_value());
}

TEST_CASE("client: an io_context torn down mid-lookup doesn't strand the host",
          "[net][client][dns][concurrency]") {
    const FakeServer server([](const Received&) { return ok(); });
    FakeResolver dns({{"slow.test", "127.0.0.1"}});
    dns.hold("slow.test");
    HttpsClient client(ClientOptions{.resolver = dns.resolver()});
    {
        asio::io_context first;
        asio::co_spawn(
            first, client.request({.url = server.url("/", "slow.test")}), asio::detached);
        first.poll();
        dns.wait_for_calls("slow.test", 1); // the lookup is running and held
    } // the waiting context dies; the lookup goes on
    dns.release();
    asio::io_context second;
    auto res = run(second, client.request({.url = server.url("/", "slow.test")}));
    REQUIRE(res.has_value());
    CHECK(res->body == "ok");
    CHECK(dns.calls("slow.test") == 1); // the second request used the first lookup
    CHECK(client.stats().dns_lookups == 1);
}

TEST_CASE("client: bytes past a response are never pooled", "[net][client][pool]") {
    std::atomic<int> seen{0};
    const FakeServer server([&](const Received&) {
        if (++seen == 1) {
            return Script{Send{http_response(200, "a") + http_response(200, "stale")}};
        }
        return ok("b");
    });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    auto second = run(ioc, client.request({.url = server.url()}));
    REQUIRE(second.has_value());
    CHECK(second->body == "b");
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: interim 1xx responses are skipped", "[net][client]") {
    const FakeServer server([](const Received&) {
        return Script{Send{"HTTP/1.1 103 Early Hints\r\nLink: </x>\r\n\r\n"},
                      Send{http_response(200, "final")}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE(res.has_value());
    CHECK(res->status == 200);
    CHECK(res->body == "final");
}

TEST_CASE("client: a slow but steady response head is not an idle timeout", "[net][client]") {
    const FakeServer server([](const Received&) {
        Script script{Send{"HTTP/1.1 200 X\r\nContent-Length: 2\r\n"}};
        for (int i = 0; i < 12; ++i) { // 1.2 s of head, never 1 s without a byte
            script.emplace_back(Pause{100ms});
            script.emplace_back(Send{std::format("X-Slow-{}: y\r\n", i)});
        }
        script.emplace_back(Send{"\r\nok"});
        return script;
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url(), .idle_timeout = 1s}));
    REQUIRE(res.has_value());
    CHECK(res->body == "ok");
}

TEST_CASE("client: a slow but steady chunk header is not an idle timeout", "[net][client]") {
    const FakeServer server([](const Received&) {
        Script script{Send{chunked_head(200, "text/plain")}};
        for (const char c : std::string_view("000000000002\r\n")) { // 1.4 s of framing
            script.emplace_back(Pause{100ms});
            script.emplace_back(Send{std::string(1, c)});
        }
        script.emplace_back(Send{"ok\r\n" + chunk({})});
        return script;
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc, client.request({.url = server.url(), .idle_timeout = 1s}));
    REQUIRE(res.has_value());
    CHECK(res->body == "ok");
}

TEST_CASE("client: a Proxy-Authorization header never reaches the origin", "[net][client][proxy]") {
    const FakeServer server([](const Received&) { return ok(); });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc,
                client.request({.url = server.url(),
                                .headers = {{.name = "Proxy-Authorization", .value = "Basic x"}}}))
                .has_value());
    CHECK(server.requests().at(0).header("Proxy-Authorization") == std::nullopt);
}

TEST_CASE("client: Connection: close is honoured", "[net][client][pool]") {
    const FakeServer server([](const Received&) { return ok("x", "Connection: close\r\n"); });
    asio::io_context ioc;
    HttpsClient client;
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: redirects", "[net][client][redirect]") {
    FakeServer other([](const Received& r) {
        return ok(std::format(
            "{} {} auth={}", r.method, r.target, r.header("Authorization").value_or("none")));
    });
    const FakeServer server([&](const Received& r) {
        if (r.target == "/307") {
            return Script{Send{http_response(307, "", "Location: /echo\r\n")}};
        }
        if (r.target == "/303") {
            return Script{Send{http_response(303, "", "Location: /echo\r\n")}};
        }
        if (r.target == "/away") {
            return Script{
                Send{http_response(302, "", std::format("Location: {}\r\n", other.url("/far")))}};
        }
        return ok(std::format("{} {} {}", r.method, r.target, r.body));
    });
    asio::io_context ioc;
    HttpsClient client;

    SECTION("307 keeps method and body on the same origin") {
        auto res = run(
            ioc, client.request({.method = Method::post, .url = server.url("/307"), .body = "b"}));
        REQUIRE(res.has_value());
        CHECK(res->body == "POST /echo b");
        CHECK(res->url.ends_with("/echo"));
    }
    SECTION("303 turns a POST into a GET without body") {
        auto res = run(
            ioc, client.request({.method = Method::post, .url = server.url("/303"), .body = "b"}));
        REQUIRE(res.has_value());
        CHECK(res->body == "GET /echo ");
    }
    SECTION("a GET crosses origins; only headers known to be safe follow it") {
        auto res = run(ioc,
                       client.request({.url = server.url("/away"),
                                       .headers = {{.name = "Authorization", .value = "Bearer s"},
                                                   {.name = "X-Goog-Api-Key", .value = "k"},
                                                   {.name = "Accept", .value = "text/plain"}}}));
        REQUIRE(res.has_value());
        CHECK(res->body == "GET /far auth=none");
        CHECK(server.requests().at(0).header("Authorization") == "Bearer s");
        const auto far = other.requests().at(0);
        CHECK(far.header("X-Goog-Api-Key") == std::nullopt);
        CHECK(far.header("Accept") == "text/plain");
    }
    SECTION("follow_redirects=false returns the 3xx") {
        auto res = run(ioc, client.request({.url = server.url("/303"), .follow_redirects = false}));
        REQUIRE(res.has_value());
        CHECK(res->status == 303);
        CHECK(res->header("location") == "/echo");
    }
}

TEST_CASE("client: TLS with a trusted CA, then session resumption", "[net][client][tls]") {
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok("secure", "Connection: close\r\n"); },
                            &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
    auto first = run(ioc, client.request({.url = server.url()}));
    REQUIRE(first.has_value());
    CHECK(first->body == "secure");
    auto second = run(ioc, client.request({.url = server.url()}));
    REQUIRE(second.has_value());
    CHECK(client.stats().tls_handshakes == 2);
    CHECK(client.stats().tls_resumed == 1);
}

TEST_CASE("client: the certificate directory answers without the bundle being read",
          "[net][client][tls]") {
    const TempDir dir;
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    asio::io_context ioc;
    // A bundle that cannot be read fails loudly once it is asked: it was not.
    HttpsClient client(ClientOptions{.ca_file = (dir.path() / "missing.pem").string(),
                                     .ca_dir = ca.write_hashed(dir.path())});
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE(res.has_value());
    CHECK(client.stats().connects == 1);
}

TEST_CASE("client: a refused server costs no other server the directory's word",
          "[net][client][tls]") {
    // A company CA only in the directory, and a self-signed site met on the way.
    const bool readable = GENERATE(true, false);
    INFO("the bundle can be read: " << readable);
    const TempDir dir;
    const auto company = TestCa::generate();
    const auto unknown = TestCa::generate();
    const auto other = TestCa::generate();
    const FakeServer router([](const Received&) { return ok("routed"); }, &company);
    const FakeServer site([](const Received&) { return ok(); }, &unknown);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = readable ? other.write_ca(dir.path())
                                                         : (dir.path() / "missing.pem").string(),
                                     .ca_dir = company.write_hashed(dir.path())});
    auto refused = run(ioc, client.request({.url = site.url()}));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == Code::tls);
    CHECK(site.requests().empty());
    auto res = run(ioc, client.request({.url = router.url()}));
    REQUIRE(res.has_value());
    CHECK(res->body == "routed");
}

TEST_CASE("client: the directory still answers after the bundle vouched for another server",
          "[net][client][tls]") {
    const TempDir dir;
    const auto company = TestCa::generate();
    const auto listed = TestCa::generate();
    const FakeServer router([](const Received&) { return ok("routed"); }, &company);
    const FakeServer site([](const Received&) { return ok(); }, &listed);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = listed.write_ca(dir.path()),
                                     .ca_dir = company.write_hashed(dir.path())});
    REQUIRE(run(ioc, client.request({.url = site.url()})).has_value());
    auto res = run(ioc, client.request({.url = router.url()}));
    REQUIRE(res.has_value());
    CHECK(res->body == "routed");
    CHECK(client.stats().connects == 4); // for each, one set of certificates says no first
}

TEST_CASE("client: the bundle has the last word on a server the directory does not know",
          "[net][client][tls]") {
    const TempDir dir;
    const auto ca = TestCa::generate();
    const auto other = TestCa::generate();
    const FakeServer server([](const Received&) { return ok("ok", "Connection: close\r\n"); }, &ca);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path()),
                                     .ca_dir = other.write_hashed(dir.path())});
    for (int i = 0; i < 2; ++i) {
        auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE(res.has_value());
    }
    CHECK(client.stats().connects == 3); // one more for the first request, none for the next
}

TEST_CASE("client: connections that resume one TLS session at a time each get a copy",
          "[net][client][tls][concurrency]") {
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok("secure", "Connection: close\r\n"); },
                            &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value()); // leaves its session
    // OpenSSL marks a session it resumed as used up. While this connection lives, that must be its
    // own copy: the cached one, which other threads resume too, is never written to.
    const auto open = run(ioc, client.open({.url = server.url()}));
    REQUIRE(open.has_value());
    CHECK(client.stats().tls_resumed == 1);
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().tls_handshakes == 3);
    CHECK(client.stats().tls_resumed == 2);
}

TEST_CASE("client: TLS by host name through the DNS cache and happy eyeballs",
          "[net][client][tls]") {
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok("named", "Connection: close\r\n"); },
                            &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
    // localhost may resolve to ::1 first; nothing listens there, so 127.0.0.1 must win.
    for (int i = 0; i < 2; ++i) {
        auto res = run(ioc, client.request({.url = server.url("/", "localhost")}));
        REQUIRE(res.has_value());
        CHECK(res->body == "named");
    }
    CHECK(client.stats().dns_lookups == 1);
    CHECK(client.stats().dns_hits == 1);
    // Which certificate a shared address answers with goes by this name; an address is none.
    REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    CHECK(server.names() == std::vector<std::string>{"localhost", "localhost", ""});
}

TEST_CASE("client: an SSE fixture streams through and parses", "[net][client][sse]") {
    const auto fixture = read_fixture("anthropic_text.sse");
    const auto want = sse_events(fixture);
    for (const std::size_t piece :
         {std::size_t{0}, std::size_t{1}, std::size_t{7}, std::size_t{64}}) {
        INFO("piece " << piece);
        const FakeServer server(
            [&](const Received&) { return lol::test::net::sse_script(fixture, piece); });
        asio::io_context ioc;
        HttpsClient client;
        lol::net::SseParser parser;
        std::vector<std::string> got;
        auto res =
            run(ioc,
                client.stream({.method = Method::post, .url = server.url("/v1/messages")},
                              [&](std::span<const char> c) {
                                  parser.feed({c.data(), c.size()});
                                  for (auto ev = parser.next(); ev && *ev; ev = parser.next()) {
                                      got.push_back(std::format(
                                          "{}|{}", ev->value().event, ev->value().data));
                                  }
                                  return Next::more;
                              }));
        REQUIRE(res.has_value());
        CHECK(res->status == 200);
        CHECK(res->body.empty());
        CHECK(got == want);
    }
}

TEST_CASE("client: stream() collects a non-2xx body for the caller", "[net][client][sse]") {
    const FakeServer server([](const Received&) {
        return Script{Send{http_response(429, R"({"error":"slow down"})", "Retry-After: 3\r\n")}};
    });
    asio::io_context ioc;
    HttpsClient client;
    bool called = false;
    auto res = run(ioc, client.stream({.url = server.url()}, [&](std::span<const char>) {
        called = true;
        return Next::more;
    }));
    REQUIRE(res.has_value());
    CHECK(res->status == 429);
    CHECK(res->body == R"({"error":"slow down"})");
    CHECK(res->header("retry-after") == "3");
    CHECK_FALSE(called);
}

TEST_CASE("client: Next::stop closes the connection", "[net][client][sse]") {
    const FakeServer server([](const Received&) {
        return Script{
            Send{chunked_head(200, "text/event-stream")}, Send{chunk("data: 1\n\n")}, AwaitClose{}};
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res =
        run(ioc,
            client.stream({.url = server.url()}, [](std::span<const char>) { return Next::stop; }));
    REQUIRE(res.has_value());
    for (int i = 0; i < 100 && server.peer_closes().empty(); ++i) {
        std::this_thread::sleep_for(5ms);
    }
    CHECK(server.peer_closes().size() == 1);
}

namespace {

// Next::done at the piece that holds `last`, as a decoder that saw the reply's end.
lol::net::OnChunk done_at(std::string_view last, std::string* got = nullptr) {
    return [last, got](std::span<const char> bytes) {
        const std::string_view piece{bytes.data(), bytes.size()};
        if (got != nullptr) {
            *got += piece;
        }
        return piece.contains(last) ? Next::done : Next::more;
    };
}

constexpr std::string_view kDone = "data: [DONE]\n\n";

// Waits for `n` connections to have been closed by the client.
std::size_t closed_by_client(const FakeServer& server, std::size_t n) {
    for (int i = 0; i < 1000 && server.peer_closes().size() < n; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    return server.peer_closes().size();
}

} // namespace

TEST_CASE("client: after Next::done the connection serves the next request",
          "[net][client][sse][pool][tls]") {
    // Failure first: the end of a chunked body comes in a packet of its own, a millisecond after
    // `data: [DONE]` (OpenRouter, 2026-12-23), so every step of a run connected anew.
    const auto ca = TestCa::generate();
    std::promise<void> seen_done;
    std::atomic<int> requests{0};
    const FakeServer server(
        [&](const Received&) {
            Script script{Send{chunked_head(200, "text/event-stream")}, Send{chunk(kDone)}};
            if (requests++ == 0) { // the end is sent once the client has said Next::done
                script.emplace_back(Call{[&] { seen_done.get_future().wait(); }});
            }
            script.emplace_back(Send{chunk("data: late\n\n") + chunk({})});
            return script;
        },
        &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path()), .end_wait = 1min});
    std::string got;
    auto on_chunk = done_at(kDone, &got);
    REQUIRE(run(ioc, client.stream({.url = server.url()}, [&](std::span<const char> bytes) {
                const auto next = on_chunk(bytes);
                if (next == Next::done) {
                    seen_done.set_value();
                }
                return next;
            })).has_value());
    CHECK(got == kDone); // what follows is nobody's
    REQUIRE(run(ioc, client.stream({.url = server.url()}, done_at(kDone))).has_value());
    CHECK(client.stats().connects == 1);
    CHECK(client.stats().tls_handshakes == 1);
    CHECK(client.stats().reused == 1);
}

TEST_CASE("client: Next::done with Content-Length and with a body the close ends",
          "[net][client][sse][pool]") {
    const FakeServer server([](const Received& req) {
        if (req.target == "/length") {
            return Script{Send{http_response(200, kDone)}};
        }
        // No length: only the close ends it, so there is nothing to wait for.
        return Script{Send{std::format("HTTP/1.1 200 X\r\n\r\n{}", kDone)}, AwaitClose{}};
    });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.end_wait = 1h});
    REQUIRE(run(ioc, client.stream({.url = server.url("/length")}, done_at(kDone))).has_value());
    REQUIRE(run(ioc, client.stream({.url = server.url("/length")}, done_at(kDone))).has_value());
    CHECK(client.stats().connects == 1);
    CHECK(client.stats().reused == 1);
    REQUIRE(run(ioc, client.stream({.url = server.url("/close")}, done_at(kDone))).has_value());
    CHECK(closed_by_client(server, 1) == 1); // the server never closes first
    REQUIRE(run(ioc, client.stream({.url = server.url("/length")}, done_at(kDone))).has_value());
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: nothing that comes after Next::done is an error, and it is never pooled",
          "[net][client][sse][pool]") {
    const std::string after = GENERATE(std::string{},               // the server hangs up
                                       std::string{"no chunk\r\n"}, // garbage
                                       std::string{"0\r\n\r\nHTTP/1.1 200 X\r\n"}); // too much
    CAPTURE(after);
    const FakeServer server([&](const Received&) {
        return Script{
            Send{chunked_head(200, "text/event-stream") + chunk(kDone)}, Send{after}, Close{}};
    });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.end_wait = 1min});
    std::string got;
    const auto first = run(ioc, client.stream({.url = server.url()}, done_at(kDone, &got)));
    REQUIRE(first.has_value());
    CHECK(first->status == 200);
    CHECK(got == kDone);
    REQUIRE(run(ioc, client.stream({.url = server.url()}, done_at(kDone))).has_value());
    CHECK(client.stats().connects == 2);
}

TEST_CASE("client: a server that never ends its bodies is waited for once",
          "[net][client][sse][pool]") {
    std::atomic<int> requests{0};
    const FakeServer server([&](const Received&) {
        Script script{Send{chunked_head(200, "text/event-stream")}};
        if (requests++ == 0) {
            script.emplace_back(Send{chunk(kDone)});
            script.emplace_back(AwaitClose{});
        } else { // whole in one packet: only a client that no longer reads on leaves it there
            script.emplace_back(Send{chunk(kDone) + chunk({})});
        }
        return script;
    });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.end_wait = 20ms});
    REQUIRE(run(ioc, client.stream({.url = server.url()}, done_at(kDone))).has_value());
    CHECK(closed_by_client(server, 1) == 1);
    REQUIRE(run(ioc, client.stream({.url = server.url()}, done_at(kDone))).has_value());
    REQUIRE(run(ioc, client.stream({.url = server.url()}, done_at(kDone))).has_value());
    CHECK(client.stats().reused == 0);
    CHECK(client.stats().connects == 3);
}

TEST_CASE("client: a cancel ends the wait for a body's end at once, and the reply stands",
          "[net][client][sse][cancel]") {
    const FakeServer server([](const Received&) {
        return Script{Send{chunked_head(200, "text/event-stream") + chunk(kDone)}, AwaitClose{}};
    });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.end_wait = 1h}); // waited out, the test would hang
    asio::cancellation_signal cancel;
    std::optional<bool> whole;
    asio::co_spawn(
        ioc,
        client.stream({.url = server.url()},
                      [&](std::span<const char>) {
                          asio::post(ioc, [&] { cancel.emit(asio::cancellation_type::terminal); });
                          return Next::done;
                      }),
        asio::bind_cancellation_slot(
            cancel.slot(), [&](std::exception_ptr e, auto r) { whole = !e && r.has_value(); }));
    ioc.run();
    CHECK(whole == true);
    CHECK(closed_by_client(server, 1) == 1);
}

TEST_CASE("client: cancellation mid-stream closes the socket at once, not at a timeout",
          "[net][client][cancel]") {
    const FakeServer server([](const Received&) {
        return Script{
            Send{chunked_head(200, "text/event-stream")}, Send{chunk("data: 1\n\n")}, AwaitClose{}};
    });
    asio::io_context ioc;
    HttpsClient client;
    asio::cancellation_signal cancel;
    std::optional<std::expected<lol::net::Response, lol::net::Error>> result;
    std::chrono::steady_clock::time_point cancelled_at;
    asio::co_spawn(ioc,
                   client.stream({.url = server.url()},
                                 [&](std::span<const char>) {
                                     // First bytes arrived: the user presses Esc.
                                     asio::post(ioc, [&] {
                                         cancelled_at = std::chrono::steady_clock::now();
                                         cancel.emit(asio::cancellation_type::terminal);
                                     });
                                     return Next::more;
                                 }),
                   asio::bind_cancellation_slot(cancel.slot(), [&](std::exception_ptr e, auto r) {
                       REQUIRE_FALSE(e);
                       result.emplace(std::move(r));
                   }));
    ioc.run();
    const auto returned_at = std::chrono::steady_clock::now();
    REQUIRE(result.has_value());
    const auto outcome = std::move(result).value_or(
        std::unexpected(lol::net::make_error(Code::closed, "the handler did not run")));
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().code == Code::cancelled);
    // The server never ends the stream: only the cancel can close it. The bound is far below the
    // 120 s idle limit and far above a loaded runner's scheduling noise.
    CHECK(returned_at - cancelled_at < 2s);
    for (int i = 0; i < 400 && server.peer_closes().empty(); ++i) {
        std::this_thread::sleep_for(5ms);
    }
    REQUIRE(server.peer_closes().size() == 1);
    CHECK(server.peer_closes().at(0) - cancelled_at < 2s);
}

TEST_CASE("client: on_chunk cancelling inline is Code::cancelled, not an exception",
          "[net][client][cancel]") {
    const FakeServer server([](const Received&) {
        return Script{
            Send{chunked_head(200, "text/event-stream")}, Send{chunk("data: 1\n\n")}, AwaitClose{}};
    });
    asio::io_context ioc;
    HttpsClient client;
    asio::cancellation_signal cancel;
    std::optional<std::expected<lol::net::Response, lol::net::Error>> result;
    asio::co_spawn(ioc,
                   client.stream({.url = server.url()},
                                 [&](std::span<const char>) {
                                     cancel.emit(asio::cancellation_type::terminal);
                                     return Next::more;
                                 }),
                   asio::bind_cancellation_slot(cancel.slot(), [&](std::exception_ptr e, auto r) {
                       REQUIRE_FALSE(e);
                       result.emplace(std::move(r));
                   }));
    ioc.run();
    REQUIRE(result.has_value());
    const auto outcome = std::move(result).value_or(
        std::unexpected(lol::net::make_error(Code::closed, "the handler did not run")));
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().code == Code::cancelled);
}

TEST_CASE("client: stream() stops reading a non-2xx body at 1 MiB", "[net][client][sse]") {
    const FakeServer server([](const Received&) {
        Script script{Send{chunked_head(429, "application/json")}};
        for (int i = 0; i < 24; ++i) { // 1.5 MiB, then never the final chunk
            script.emplace_back(Send{chunk(std::string(std::size_t{64} << 10U, 'e'))});
        }
        script.emplace_back(AwaitClose{});
        return script;
    });
    asio::io_context ioc;
    HttpsClient client;
    auto res = run(ioc,
                   client.stream({.url = server.url(), .idle_timeout = 10s},
                                 [](std::span<const char>) { return Next::more; }));
    REQUIRE(res.has_value());
    CHECK(res->status == 429);
    CHECK(res->body.size() == std::size_t{1} << 20U);
}

TEST_CASE("client: a TLS server that closes without a word ends a page, and nothing else",
          "[net][client]") {
    // Failure first: a page of such a server was "reading response body: stream truncated".
    const auto ca = TestCa::generate();
    const FakeServer server(
        [](const Received& r) {
            const std::string_view head = r.target == "/length"
                                              ? "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n"
                                              : "HTTP/1.1 200 OK\r\n\r\n";
            return r.target == "/chunks"
                       ? Script{Send{chunked_head(200, "text/html")},
                                Send{chunk("<p>half")},
                                Close{}}
                       : Script{Send{std::string(head) + "<p>all of it"}, Close{}};
        },
        &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
    const auto ask = [&](std::string_view path, bool page) {
        return run(ioc, client.request({.url = server.url(path), .close_ends_body = page}));
    };
    const auto page = ask("/", true);
    REQUIRE(page.has_value());
    CHECK(page->body == "<p>all of it");
    // A reply of a model, a download: it may have been cut on the way.
    const auto reply = ask("/", false);
    REQUIRE_FALSE(reply.has_value());
    CHECK(reply.error().code == Code::closed);
    for (const auto* cut : {"/length", "/chunks"}) {
        INFO(cut);
        const auto got = ask(cut, true);
        REQUIRE_FALSE(got.has_value());
        CHECK(got.error().code == Code::closed);
    }
}

TEST_CASE("client: HTTPS through a CONNECT proxy with credentials", "[net][client][proxy]") {
    const FakeProxy proxy;
    const auto ca = TestCa::generate("DNS:api.example.com");
    const FakeServer server([](const Received&) { return ok("tunnelled"); }, &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{
        .proxy = {.https = proxy.url("user:pa%20ss"), .http = {}, .no_proxy = "example.invalid"},
        .ca_file = ca.write_ca(dir.path())});
    auto res = run(ioc, client.request({.url = server.url("/", "api.example.com")}));
    REQUIRE(res.has_value());
    CHECK(res->body == "tunnelled");
    const auto seen = proxy.seen();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].method == "CONNECT");
    CHECK(seen[0].target == std::format("api.example.com:{}", server.port()));
    CHECK(seen[0].proxy_authorization == "Basic dXNlcjpwYSBzcw=="); // user:pa ss
}

TEST_CASE("client: plain HTTP through a proxy uses absolute-form", "[net][client][proxy]") {
    const FakeProxy proxy(200, "from proxy");
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.proxy = {.https = {}, .http = proxy.url(), .no_proxy = {}}});
    auto res = run(ioc, client.request({.url = "http://origin.invalid:8080/p?q=1"}));
    REQUIRE(res.has_value());
    CHECK(res->body == "from proxy");
    REQUIRE(proxy.seen().size() == 1);
    CHECK(proxy.seen()[0].target == "http://origin.invalid:8080/p?q=1");
}

TEST_CASE("client: NO_PROXY bypasses the proxy", "[net][client][proxy]") {
    const FakeProxy proxy;
    const FakeServer server([](const Received&) { return ok("direct"); });
    const FakeResolver dns({{"llm.test", "127.0.0.1"}});
    asio::io_context ioc;
    HttpsClient client(
        ClientOptions{.proxy = {.https = {}, .http = proxy.url(), .no_proxy = "llm.test"},
                      .resolver = dns.resolver()});
    auto res = run(ioc, client.request({.url = server.url("/", "llm.test")}));
    REQUIRE(res.has_value());
    CHECK(res->body == "direct");
    CHECK(proxy.seen().empty());
}

TEST_CASE("client: a server on this machine never hears of the proxy", "[net][client][proxy]") {
    const FakeProxy proxy;
    const FakeServer server([](const Received&) { return ok("direct"); });
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.proxy = {.https = {}, .http = proxy.url(), .no_proxy = {}}});
    auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE(res.has_value());
    CHECK(res->body == "direct");
    CHECK(proxy.seen().empty());
}

TEST_CASE("dial: IPv6 first, families interleaved", "[net][dial]") {
    using asio::ip::make_address;
    using asio::ip::tcp;
    const std::vector<tcp::endpoint> in = {{make_address("10.0.0.1"), 1},
                                           {make_address("10.0.0.2"), 1},
                                           {make_address("::2"), 1},
                                           {make_address("::3"), 1},
                                           {make_address("::4"), 1}};
    const auto out = lol::net::detail::interleave_families(in);
    const std::vector<std::string> want = {"::2", "10.0.0.1", "::3", "10.0.0.2", "::4"};
    REQUIRE(out.size() == want.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        CHECK(out[i].address().to_string() == want[i]);
    }
}

TEST_CASE("dial: a refused endpoint falls through to the next at once", "[net][dial]") {
    using asio::ip::tcp;
    asio::io_context ioc;
    const tcp::acceptor good(ioc, {asio::ip::make_address("127.0.0.1"), 0});
    std::uint16_t dead_port = 0;
    {
        const tcp::acceptor dead(ioc, {asio::ip::make_address("127.0.0.1"), 0});
        dead_port = dead.local_endpoint().port();
    }
    const auto start = std::chrono::steady_clock::now();
    auto socket = run(
        ioc,
        lol::net::detail::dial(
            {{asio::ip::make_address("127.0.0.1"), dead_port}, good.local_endpoint()}, 10s, 10s));
    REQUIRE(socket.has_value());
    CHECK(socket->remote_endpoint().port() == good.local_endpoint().port());
    CHECK(std::chrono::steady_clock::now() - start < 2s); // did not wait out the 10 s delay

    auto none = run(
        ioc, lol::net::detail::dial({{asio::ip::make_address("127.0.0.1"), dead_port}}, 10ms, 10s));
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().code == Code::connect);
}

TEST_CASE("client: concurrent requests share one pool safely", "[net][client][concurrency]") {
    const FakeServer server([](const Received& r) { return ok(r.target); });
    asio::thread_pool pool(4);
    {
        HttpsClient client(ClientOptions{.max_idle_per_host = 4});
        // Two waves of 32 in parallel: the second must find connections the first pooled.
        constexpr int kWave = 32;
        std::atomic<int> good{0};
        for (int wave = 0; wave < 2; ++wave) {
            std::vector<std::future<void>> done;
            for (int i = 0; i < kWave; ++i) {
                const auto path = std::format("/{}/{}", wave, i);
                done.push_back(
                    asio::co_spawn(asio::make_strand(pool),
                                   fetch_and_count(&client, server.url(path), path, &good),
                                   asio::use_future));
            }
            for (auto& f : done) {
                f.get();
            }
        }
        CHECK(good == 2 * kWave);
        const auto stats = client.stats();
        CHECK(stats.connects + stats.reused == 2 * kWave);
        CHECK(stats.reused > 0);
    }
    pool.join();
}

// ---- pre-warm ------------------------------------------------------------------------

TEST_CASE("prewarm: a warm that cannot connect pools nothing and says why",
          "[net][client][prewarm]") {
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.connect_timeout = 200ms});
    auto warmed = run(ioc, client.warm("http://127.0.0.1:1/"));
    REQUIRE_FALSE(warmed.has_value());
    CHECK(warmed.error().code == Code::connect);
    auto bad = run(ioc, client.warm("not a url"));
    REQUIRE_FALSE(bad.has_value());
    CHECK(client.stats().connects == 0);
}

TEST_CASE("prewarm: a cancelled warm stops in its lookup and pools nothing",
          "[net][client][prewarm]") {
    FakeResolver dns({{"slow.test", "127.0.0.1"}});
    dns.hold("slow.test");
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.resolver = dns.resolver(), .connect_timeout = 10s});
    asio::cancellation_signal cancel;
    std::optional<std::expected<bool, lol::net::Error>> result;
    // Completes with nothing: a completion carrying the expected trips GCC 14's
    // -Wmaybe-uninitialized inside co_spawn. Captureless; its state comes in as parameters.
    constexpr auto warm_into =
        [](HttpsClient& c,
           std::optional<std::expected<bool, lol::net::Error>>& out) -> asio::awaitable<void> {
        out.emplace(co_await c.warm("http://slow.test:9/"));
    };
    asio::co_spawn(ioc,
                   warm_into(client, result),
                   asio::bind_cancellation_slot(cancel.slot(), [](const std::exception_ptr&) {}));
    std::jthread canceller([&] {
        dns.wait_for_calls("slow.test", 1);
        asio::post(ioc, [&] { cancel.emit(asio::cancellation_type::terminal); });
    });
    const auto started = std::chrono::steady_clock::now();
    ioc.run();
    const auto* warmed = result ? &*result : nullptr;
    REQUIRE(warmed != nullptr);
    REQUIRE_FALSE(warmed->has_value());
    CHECK(warmed->error().code == Code::cancelled);
    CHECK(std::chrono::steady_clock::now() - started < 2s);
    CHECK(client.stats().connects == 0);
}

TEST_CASE("prewarm: the first request reuses the warmed TLS connection", "[net][client][prewarm]") {
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok("secure"); }, &ca);
    const TempDir dir;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
    REQUIRE(run(ioc, client.warm(server.url())).has_value());
    CHECK(client.stats().connects == 1);
    CHECK(client.stats().tls_handshakes == 1);
    CHECK(server.requests().empty()); // nothing is sent

    // A second warm finds it pooled and opens nothing.
    REQUIRE(run(ioc, client.warm(server.url("/v1/models"))).has_value());
    CHECK(client.stats().connects == 1);

    auto first = run(ioc, client.request({.method = Method::post, .url = server.url("/v1")}));
    REQUIRE(first.has_value());
    CHECK(first->body == "secure");
    CHECK(client.stats().connects == 1);
    CHECK(client.stats().reused == 1);
    CHECK(client.stats().tls_handshakes == 1);
    CHECK(server.connections() == 1);
}

TEST_CASE("prewarm: a connection warmed on another io_context is not lent",
          "[net][client][prewarm]") {
    const FakeServer server([](const Received&) { return ok(); });
    asio::io_context warm_on;
    asio::io_context ask_on;
    HttpsClient client;
    REQUIRE(run(warm_on, client.warm(server.url())).has_value());
    REQUIRE(run(ask_on, client.request({.url = server.url()})).has_value());
    CHECK(client.stats().connects == 2);
    CHECK(client.stats().reused == 0);
}
