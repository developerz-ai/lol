#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace lol::e2e {

struct HttpRequest {
    std::string method;
    std::string target;
    std::vector<std::pair<std::string, std::string>> headers; // names lower-cased
    std::string body;

    [[nodiscard]] std::string header(std::string_view name) const;
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    // For SSE: the body is sent in pieces split at blank lines, with this pause between them,
    // so the client really streams. Zero sends it in one write.
    std::chrono::milliseconds event_gap{0};
    // The connection is reset (RST) after this many bytes of the body; 0 = never.
    std::size_t reset_after = 0;
};

using Responder = std::function<HttpResponse(const HttpRequest&)>;

// A model provider on 127.0.0.1:<ephemeral port>, plain HTTP/1.1 with keep-alive. Every
// request is recorded and answered by the responder (called on the connection's thread,
// serialised by a mutex, so a scripted responder needs no locking of its own). The
// destructor closes the listener and every connection and joins all threads.
// Strict: a model call the vendor would refuse (tests/support/strict_wire.hpp) never reaches
// the responder; it gets the vendor's 400 and is listed by refusals().
class FakeProvider {
public:
    [[nodiscard]] static std::expected<std::unique_ptr<FakeProvider>, std::string>
    start(Responder responder);

    ~FakeProvider();
    FakeProvider(const FakeProvider&) = delete;
    FakeProvider& operator=(const FakeProvider&) = delete;
    FakeProvider(FakeProvider&&) = delete;
    FakeProvider& operator=(FakeProvider&&) = delete;

    [[nodiscard]] std::uint16_t port() const { return port_; }

    [[nodiscard]] std::string base_url() const;

    // Thousands of requests would fill the memory: from now on requests() stays as it is.
    void forget_requests() { keep_ = false; }

    // A copy of every request so far, in arrival order.
    [[nodiscard]] std::vector<HttpRequest> requests() const;

    // The model calls so far whose body holds `text`; asked often, so nothing is copied.
    [[nodiscard]] std::size_t posts_with(std::string_view text) const;

    // The vendor's error body of each model call the strict checker refused, in order.
    [[nodiscard]] std::vector<std::string> refusals() const;
    // The refusals, one per line, for a failing test's INFO.
    [[nodiscard]] std::string refusals_text() const;

private:
    FakeProvider(int listen_fd, std::array<int, 2> wake, std::uint16_t port, Responder responder);
    void accept_loop();
    void serve(int fd);          // one connection; closes fd when done
    void serve_requests(int fd); // the request loop; returns when the connection is over

    int listen_fd_;
    int wake_fd_; // readable once the destructor wrote to the other end: every loop stops
    int wake_write_;
    std::uint16_t port_;
    Responder responder_;
    mutable std::mutex
        mutex_; // guards requests_, refusals_, conns_ (open sockets only), responder_ calls
    std::vector<HttpRequest> requests_;
    std::vector<std::string> refusals_;
    std::vector<int> conns_;
    std::vector<std::thread> threads_;
    std::atomic<bool> keep_{true};
    std::atomic<bool> stopping_{false};
    std::thread acceptor_;
};

} // namespace lol::e2e
