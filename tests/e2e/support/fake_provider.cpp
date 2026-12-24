#include "fake_provider.hpp"

#include "lol/os/process.hpp"

#include "../../support/strict_wire.hpp"
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/sockios.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <format>
#include <fstream>
#include <string_view>
#include <system_error>

namespace lol::e2e {

namespace {

constexpr std::size_t kMaxRequest = std::size_t{64} * 1024 * 1024;

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return s;
}

std::string_view reason(int status) {
    switch (status) {
    case 200:
        return "OK";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 404:
        return "Not Found";
    case 429:
        return "Too Many Requests";
    case 500:
        return "Internal Server Error";
    default:
        return "Status";
    }
}

// Waits until `fd` is readable or the server stops; false when stopping.
bool wait_readable(int fd, int wake_fd) {
    std::array<pollfd, 2> fds{pollfd{.fd = fd, .events = POLLIN, .revents = 0},
                              pollfd{.fd = wake_fd, .events = POLLIN, .revents = 0}};
    while (true) {
        const int r = ::poll(fds.data(), fds.size(), -1);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        return r > 0 && fds[1].revents == 0;
    }
}

// Has the client read everything sent on `fd`? A reset throws away what still waits on its side.
bool client_read_all(int fd) {
#if defined(__APPLE__)
    int unacknowledged = 0;
    socklen_t len = sizeof unacknowledged;
    return ::getsockopt(fd, SOL_SOCKET, SO_NWRITE, &unacknowledged, &len) != 0 ||
           unacknowledged == 0; // macOS does not say what the client's side still holds
#else
    int unacknowledged = 0;
    sockaddr_in here{};
    sockaddr_in client{};
    socklen_t here_len = sizeof here;
    socklen_t client_len = sizeof client;
    // sockaddr_in → sockaddr: see FakeProvider::start.
    if (::ioctl(fd, SIOCOUTQ, &unacknowledged) != 0 ||
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&here), &here_len) != 0 ||
        ::getpeername(fd, reinterpret_cast<sockaddr*>(&client), &client_len) != 0) {
        return true; // the connection is gone
    }
    if (unacknowledged > 0) {
        return false;
    }
    // The client's end of the connection: `<local> <remote> <state> <tx_queue>:<rx_queue> …`, hex.
    const auto ends = std::format(" {:08X}:{:04X} {:08X}:{:04X} ",
                                  client.sin_addr.s_addr,
                                  ntohs(client.sin_port),
                                  here.sin_addr.s_addr,
                                  ntohs(here.sin_port));
    constexpr std::size_t kToRxQueue = 3 + 9; // past the state and tx_queue
    std::ifstream sockets("/proc/net/tcp");
    for (std::string line; std::getline(sockets, line);) {
        if (const auto at = line.find(ends); at != std::string::npos) {
            return line.compare(at + ends.size() + kToRxQueue, 8, "00000000") == 0;
        }
    }
    return true;
#endif
}

// `fd` with the close-on-exec flag, which macOS's socket() and accept() take no argument for.
int cloexec(int fd) {
    if (fd >= 0) {
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    return fd;
}

bool send_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto n = ::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

// Parses the head of a request ("METHOD target HTTP/1.1\r\nName: value\r\n..."), lower-casing
// header names. False when malformed.
bool parse_head(std::string_view head, HttpRequest& req) {
    const auto line_end = head.find("\r\n");
    const auto request_line = head.substr(0, line_end);
    const auto sp1 = request_line.find(' ');
    const auto sp2 = request_line.rfind(' ');
    if (sp1 == std::string_view::npos || sp2 == sp1) {
        return false;
    }
    req.method = request_line.substr(0, sp1);
    req.target = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
    auto rest = line_end == std::string_view::npos ? std::string_view{} : head.substr(line_end + 2);
    while (!rest.empty()) {
        const auto eol = rest.find("\r\n");
        const auto line = rest.substr(0, eol);
        rest = eol == std::string_view::npos ? std::string_view{} : rest.substr(eol + 2);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        req.headers.emplace_back(lower(trim(line.substr(0, colon))),
                                 std::string{trim(line.substr(colon + 1))});
    }
    return true;
}

} // namespace

std::string HttpRequest::header(std::string_view name) const {
    const auto key = lower(name);
    for (const auto& [k, v] : headers) {
        if (k == key) {
            return v;
        }
    }
    return {};
}

std::expected<std::unique_ptr<FakeProvider>, std::string> FakeProvider::start(Responder responder) {
    const int fd = cloexec(::socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) {
        return std::unexpected(std::format("socket: {}", std::generic_category().message(errno)));
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    socklen_t len = sizeof addr;
    // sockaddr_in → sockaddr is the documented BSD sockets idiom; no other way to call bind.
    auto* const sa = reinterpret_cast<sockaddr*>(&addr); // NOLINT(*-reinterpret-cast)
    if (::bind(fd, sa, sizeof addr) != 0 || ::listen(fd, 64) != 0 ||
        ::getsockname(fd, sa, &len) != 0) {
        const auto err =
            std::format("bind/listen 127.0.0.1:0: {}", std::generic_category().message(errno));
        ::close(fd);
        return std::unexpected(err);
    }
    std::array<int, 2> wake{-1, -1}; // a byte in it stays: every loop sees it
    if (os::pipe2(wake.data(), O_CLOEXEC) != 0) {
        const auto err = std::format("pipe: {}", std::generic_category().message(errno));
        ::close(fd);
        return std::unexpected(err);
    }
    return std::unique_ptr<FakeProvider>(
        new FakeProvider(fd, wake, ntohs(addr.sin_port), std::move(responder)));
}

FakeProvider::FakeProvider(int listen_fd,
                           std::array<int, 2> wake,
                           std::uint16_t port,
                           Responder responder)
    : listen_fd_(listen_fd)
    , wake_fd_(wake[0])
    , wake_write_(wake[1])
    , port_(port)
    , responder_(std::move(responder))
    , acceptor_([this] { accept_loop(); }) {
}

FakeProvider::~FakeProvider() {
    stopping_ = true;
    const std::uint64_t one = 1;
    if (::write(wake_write_, &one, sizeof one) != sizeof one) {
        // Every loop also checks stopping_ after its poll; shutdown below unblocks reads.
        std::perror("e2e: fake provider wake");
    }
    acceptor_.join();
    {
        const std::scoped_lock lock(mutex_);
        for (const int fd : conns_) {
            ::shutdown(fd, SHUT_RDWR);
        }
    }
    for (auto& t : threads_) {
        t.join(); // each worker closed its own socket on the way out
    }
    ::close(listen_fd_);
    ::close(wake_fd_);
    ::close(wake_write_);
}

std::string FakeProvider::base_url() const {
    return std::format("http://127.0.0.1:{}", port_);
}

std::vector<HttpRequest> FakeProvider::requests() const {
    const std::scoped_lock lock(mutex_);
    return requests_;
}

std::size_t FakeProvider::posts_with(std::string_view text) const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(std::ranges::count_if(requests_, [text](const HttpRequest& r) {
        return r.method == "POST" && r.body.contains(text);
    }));
}

std::vector<std::string> FakeProvider::refusals() const {
    const std::scoped_lock lock(mutex_);
    return refusals_;
}

std::string FakeProvider::refusals_text() const {
    std::string out;
    for (const auto& r : refusals()) {
        out += r + "\n";
    }
    return out;
}

void FakeProvider::accept_loop() {
    while (!stopping_ && wait_readable(listen_fd_, wake_fd_)) {
        const int fd = cloexec(::accept(listen_fd_, nullptr, nullptr));
        if (fd < 0) {
            continue;
        }
        const std::scoped_lock lock(mutex_);
        conns_.push_back(fd);
        threads_.emplace_back([this, fd] { serve(fd); });
    }
}

void FakeProvider::serve(int fd) {
    serve_requests(fd);
    // Close as soon as the connection is done (a client waiting for EOF after
    // `Connection: close` sees it now); under the lock, so the destructor never shuts down an fd
    // number that was closed and reused.
    const std::scoped_lock lock(mutex_);
    std::erase(conns_, fd);
    ::close(fd);
}

void FakeProvider::serve_requests(int fd) {
    std::string buf;
    std::array<char, 16384> chunk{};
    while (!stopping_) {
        // Head.
        std::size_t head_end = std::string::npos;
        while ((head_end = buf.find("\r\n\r\n")) == std::string::npos) {
            if (buf.size() > kMaxRequest || !wait_readable(fd, wake_fd_)) {
                return;
            }
            const auto n = ::recv(fd, chunk.data(), chunk.size(), 0);
            if (n <= 0) {
                return; // client closed the keep-alive connection
            }
            buf.append(chunk.data(), static_cast<std::size_t>(n));
        }
        HttpRequest req;
        if (!parse_head(std::string_view{buf}.substr(0, head_end), req)) {
            send_all(fd,
                     "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            return;
        }
        buf.erase(0, head_end + 4);
        // Body: Content-Length only; lol's client never sends a chunked request body.
        std::size_t length = 0;
        const auto cl = req.header("content-length");
        if (!cl.empty() &&
            std::from_chars(cl.data(), cl.data() + cl.size(), length).ec != std::errc{}) {
            return;
        }
        if (length > kMaxRequest) {
            return;
        }
        while (buf.size() < length) {
            if (!wait_readable(fd, wake_fd_)) {
                return;
            }
            const auto n = ::recv(fd, chunk.data(), chunk.size(), 0);
            if (n <= 0) {
                return;
            }
            buf.append(chunk.data(), static_cast<std::size_t>(n));
        }
        req.body = buf.substr(0, length);
        buf.erase(0, length);

        HttpResponse res;
        {
            const std::scoped_lock lock(mutex_);
            if (keep_) {
                requests_.push_back(req);
            }
            const auto wire = test::strict::wire_of(req.method, req.target);
            auto refusal = wire ? test::strict::check(*wire, req.body) : std::nullopt;
            if (refusal) {
                refusals_.push_back(refusal->body);
                res = HttpResponse{.status = refusal->status,
                                   .content_type = "application/json",
                                   .body = std::move(refusal->body)};
            } else {
                res = responder_(req);
            }
        }
        const bool close = lower(req.header("connection")) == "close";
        const auto head = std::format("HTTP/1.1 {} {}\r\nContent-Type: {}\r\nContent-Length: "
                                      "{}\r\nCache-Control: no-cache\r\nConnection: {}\r\n\r\n",
                                      res.status,
                                      reason(res.status),
                                      res.content_type,
                                      res.body.size(),
                                      close ? "close" : "keep-alive");
        if (!send_all(fd, head)) {
            return;
        }
        if (res.reset_after > 0) {
            if (send_all(fd, std::string_view{res.body}.substr(0, res.reset_after))) {
                const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds{10};
                pollfd wake{.fd = wake_fd_, .events = POLLIN, .revents = 0};
                while (!client_read_all(fd) && std::chrono::steady_clock::now() < give_up &&
                       ::poll(&wake, 1, 1) == 0) {
                }
                const linger at_once{.l_onoff = 1, .l_linger = 0};
                (void)::setsockopt(fd, SOL_SOCKET, SO_LINGER, &at_once, sizeof at_once);
            }
            return;
        }
        std::string_view body = res.body;
        while (!body.empty()) {
            auto cut = res.event_gap.count() > 0 ? body.find("\n\n") : std::string_view::npos;
            cut = cut == std::string_view::npos ? body.size() : cut + 2;
            if (!send_all(fd, body.substr(0, cut))) {
                return;
            }
            body.remove_prefix(cut);
            if (!body.empty()) {
                pollfd wake{.fd = wake_fd_, .events = POLLIN, .revents = 0};
                if (::poll(&wake, 1, static_cast<int>(res.event_gap.count())) != 0) {
                    return; // stopping
                }
            }
        }
        if (close) {
            return;
        }
    }
}

} // namespace lol::e2e
