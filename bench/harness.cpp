// lol-bench: measures the budgets of docs/idea/12-architecture.md against a real lol binary and
// compares them with a committed baseline. Standalone on purpose (no vcpkg, no lol headers): it
// measures the binary from the outside, so it builds in seconds with any C++23 compiler.
//
//   lol-bench run --lol <path> [--binary <path>] [--only a,b] [--runs N] [--wrap "<cmd …>"]
//                 [--slow F] [--out <file>]
//   lol-bench compare --results <file> --baseline <file> --budgets <file> [--tolerance 0.20]
//
// Metrics (all lower is better):
//   startup_ms      median wall time of `lol -v`
//   startup_rss_mb  peak RSS of `lol -v` (ru_maxrss), reported without a budget
//   binary_mb       size of --binary (run.sh passes a stripped copy)
//   idle_rss_mb     RSS of the REPL (in a pty) after 2 s idle, lol plus its descendants
//   stream_rss_mb   peak RSS of `lol -p` while 6 subagents stream from the fake provider
//                   (both on a warm start, see warm_up; the median of up to 5 runs)
//   first_token_ms  median spawn → first `{"t":"text"` line of `lol -p --json` against a
//                   zero-latency fake provider, with no program on PATH: lol's own overhead
//   first_token_repo_ms  the same with git on PATH, as a user has it: also the wait for the git
//                   calls whose answers are in the first request
//
// The fake provider is an OpenAI-compatible server on 127.0.0.1:0 (chat completions, SSE or
// JSON). lol finds it through OPENAI_BASE_URL, with HOME and XDG dirs in a temp dir: no real key
// and no real config are ever used. Only the unmeasured warm-up uses the network, for lol's
// models.dev catalog; measured runs reach nothing but the fake provider.

#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pty.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

template <class T>
using Result = std::expected<T, std::string>;

constexpr std::string_view kModel = "bench-model";
constexpr std::string_view kSubagentMarker = "lol-bench-subagent";
constexpr std::string_view kJudgeMarker = "You are the judge of an autonomous engineering run";
constexpr int kSubagents = 6;

std::string errno_text(std::string_view what) {
    return std::format("{}: {}", what, std::generic_category().message(errno));
}

double ms_between(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

double median(std::vector<double> v) {
    std::ranges::sort(v);
    const auto n = v.size();
    return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char c : s) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                out += std::format("\\u{:04x}", static_cast<unsigned>(c));
            } else {
                out += c;
            }
        }
    }
    return out;
}

// ---------- RAII handles ----------

class Fd {
public:
    Fd() = default;

    explicit Fd(int fd) : fd_(fd) {}

    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}

    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            reset();
            fd_ = std::exchange(o.fd_, -1);
        }
        return *this;
    }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;

    ~Fd() { reset(); }

    [[nodiscard]] int get() const { return fd_; }

    void reset() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = -1;
    }

private:
    int fd_ = -1;
};

class TempDir {
public:
    static Result<TempDir> make() {
        std::error_code ec;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec) {
            return std::unexpected("temp dir: " + ec.message());
        }
        std::string tmpl = (base / "lol-bench-XXXXXX").string();
        if (::mkdtemp(tmpl.data()) == nullptr) {
            return std::unexpected(errno_text("mkdtemp"));
        }
        return TempDir(std::filesystem::path(tmpl));
    }

    TempDir(TempDir&& o) noexcept : path_(std::exchange(o.path_, {})) {}

    TempDir& operator=(TempDir&&) = delete;
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    ~TempDir() {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
            if (ec) {
                std::println(
                    stderr, "lol-bench: could not remove {}: {}", path_.string(), ec.message());
            }
        }
    }

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    explicit TempDir(std::filesystem::path p) : path_(std::move(p)) {}

    std::filesystem::path path_;
};

// ---------- child processes ----------

enum class Output { devnull, pipe, pty };

struct SpawnSpec {
    std::vector<std::string> argv;
    std::vector<std::string> env;
    std::filesystem::path cwd;
    Output out = Output::devnull;
};

Result<std::string> resolve_program(const std::string& name, const std::vector<std::string>& env) {
    if (name.find('/') != std::string::npos) {
        std::error_code ec;
        auto abs = std::filesystem::absolute(name, ec); // the child chdirs before exec
        if (ec) {
            return std::unexpected(std::format("{}: {}", name, ec.message()));
        }
        return abs.string();
    }
    std::string path_var = "/usr/bin:/bin";
    for (const auto& kv : env) {
        if (kv.starts_with("PATH=")) {
            path_var = kv.substr(5);
        }
    }
    std::string_view rest = path_var;
    while (!rest.empty()) {
        const auto colon = rest.find(':');
        const auto dir = rest.substr(0, colon);
        const auto candidate = std::filesystem::path(dir) / name;
        if (::access(candidate.c_str(), X_OK) == 0) {
            return candidate.string();
        }
        rest = colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
    }
    return std::unexpected(std::format("{}: not found on PATH", name));
}

// Owns a spawned process. The destructor kills it and everything it started (descendants are
// found through /proc, since lol puts its own children in their own process groups) and reaps it.
class Child {
public:
    static Result<Child> spawn(const SpawnSpec& spec);

    Child(Child&& o) noexcept
        : pid_(std::exchange(o.pid_, -1)), out_(std::move(o.out_)), status_(o.status_) {}

    Child& operator=(Child&&) = delete;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    ~Child() { kill_all(); }

    [[nodiscard]] pid_t pid() const { return pid_; }

    [[nodiscard]] int out_fd() const { return out_.get(); }

    // Exit code, or 128 + signal.
    Result<int> wait() {
        if (status_) {
            return *status_;
        }
        int st = 0;
        while (::wait4(pid_, &st, 0, &usage_) < 0) {
            if (errno != EINTR) {
                return std::unexpected(errno_text("wait4"));
            }
        }
        status_ = decode(st);
        return *status_;
    }

    // The child's peak RSS in KiB (the kernel's ru_maxrss), once wait() reaped it; 0 before.
    [[nodiscard]] long max_rss_kib() const { return status_ ? usage_.ru_maxrss : 0; }

    // Exit code if the child exited within `limit`, an error otherwise (it keeps running).
    Result<int> wait_for(std::chrono::milliseconds limit) {
        const auto deadline = Clock::now() + limit;
        while (!status_) {
            int st = 0;
            const pid_t r = ::waitpid(pid_, &st, WNOHANG);
            if (r < 0 && errno != EINTR) {
                return std::unexpected(errno_text("waitpid"));
            }
            if (r == pid_) {
                status_ = decode(st);
                break;
            }
            if (Clock::now() >= deadline) {
                return std::unexpected(std::format("still running after {} ms", limit.count()));
            }
            std::this_thread::sleep_for(2ms);
        }
        return *status_;
    }

    [[nodiscard]] bool running() {
        if (status_) {
            return false;
        }
        int st = 0;
        if (::waitpid(pid_, &st, WNOHANG) == pid_) {
            status_ = decode(st);
            return false;
        }
        return true;
    }

private:
    Child(pid_t pid, Fd out) : pid_(pid), out_(std::move(out)) {}

    static int decode(int st) { return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st); }

    void kill_all();

    pid_t pid_ = -1;
    Fd out_;
    std::optional<int> status_;
    rusage usage_{};
};

Result<Child> Child::spawn(const SpawnSpec& spec) {
    auto program = resolve_program(spec.argv.at(0), spec.env);
    if (!program) {
        return std::unexpected(program.error());
    }
    // Everything the child touches is built before fork: only async-signal-safe calls after it.
    std::vector<char*> argv;
    for (const auto& a : spec.argv) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);
    std::vector<char*> envp;
    for (const auto& e : spec.env) {
        envp.push_back(const_cast<char*>(e.c_str()));
    }
    envp.push_back(nullptr);
    const std::string cwd = spec.cwd.string();

    Fd parent_end;
    Fd child_end;
    if (spec.out == Output::pipe) {
        int p[2];
        if (::pipe2(p, O_CLOEXEC) != 0) {
            return std::unexpected(errno_text("pipe2"));
        }
        parent_end = Fd(p[0]);
        child_end = Fd(p[1]);
    } else if (spec.out == Output::pty) {
        int master = -1;
        int slave = -1;
        winsize ws{.ws_row = 40, .ws_col = 120, .ws_xpixel = 0, .ws_ypixel = 0};
        if (::openpty(&master, &slave, nullptr, nullptr, &ws) != 0) {
            return std::unexpected(errno_text("openpty"));
        }
        parent_end = Fd(master);
        child_end = Fd(slave);
        ::fcntl(master, F_SETFD, FD_CLOEXEC);
        ::fcntl(slave, F_SETFD, FD_CLOEXEC);
    }
    Fd devnull(::open("/dev/null", O_RDWR | O_CLOEXEC));
    if (devnull.get() < 0) {
        return std::unexpected(errno_text("open /dev/null"));
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        return std::unexpected(errno_text("fork"));
    }
    if (pid == 0) {
        if (spec.out == Output::pty) {
            ::setsid();
            ::ioctl(child_end.get(), TIOCSCTTY, 0);
            ::dup2(child_end.get(), 0);
            ::dup2(child_end.get(), 1);
            ::dup2(child_end.get(), 2);
        } else {
            ::setpgid(0, 0);
            ::dup2(devnull.get(), 0);
            ::dup2(spec.out == Output::pipe ? child_end.get() : devnull.get(), 1);
            ::dup2(devnull.get(), 2);
        }
        if (::chdir(cwd.c_str()) != 0) {
            ::_exit(126);
        }
        ::execve(program->c_str(), argv.data(), envp.data());
        ::_exit(127);
    }
    return Child(pid, std::move(parent_end));
}

// pid → parent pid for every live process.
std::map<pid_t, pid_t> process_parents() {
    std::map<pid_t, pid_t> parents;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
        const auto name = entry.path().filename().string();
        pid_t pid = 0;
        if (std::from_chars(name.data(), name.data() + name.size(), pid).ec != std::errc{}) {
            continue;
        }
        // A process can exit between readdir and open: a missing stat file is that race, not an
        // error, and the process simply has no RSS left to count.
        std::FILE* f = std::fopen(std::format("/proc/{}/stat", pid).c_str(), "re");
        if (f == nullptr) {
            continue;
        }
        char buf[512];
        const size_t n = std::fread(buf, 1, sizeof buf - 1, f);
        std::fclose(f);
        const std::string_view stat(buf, n);
        const auto close_paren = stat.rfind(')');
        if (close_paren == std::string_view::npos) {
            continue;
        }
        // After "pid (comm)": " S ppid …"
        const auto rest = stat.substr(close_paren + 2);
        const auto sp = rest.find(' ');
        if (sp == std::string_view::npos) {
            continue;
        }
        const auto ppid_str = rest.substr(sp + 1);
        pid_t ppid = 0;
        std::from_chars(ppid_str.data(), ppid_str.data() + ppid_str.size(), ppid);
        parents[pid] = ppid;
    }
    return parents;
}

std::vector<pid_t> descendants_and_self(pid_t root) {
    const auto parents = process_parents();
    std::vector<pid_t> out{root};
    for (size_t i = 0; i < out.size(); ++i) {
        for (const auto& [pid, ppid] : parents) {
            if (ppid == out[i]) {
                out.push_back(pid);
            }
        }
    }
    return out;
}

// VmRSS in kB, 0 when the process is gone.
long rss_kb(pid_t pid) {
    std::FILE* f = std::fopen(std::format("/proc/{}/status", pid).c_str(), "re");
    if (f == nullptr) {
        return 0;
    }
    long kb = 0;
    char line[256];
    while (std::fgets(line, sizeof line, f) != nullptr) {
        if (std::strncmp(line, "VmRSS:", 6) == 0) {
            kb = std::strtol(line + 6, nullptr, 10);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

long tree_rss_kb(pid_t root) {
    long total = 0;
    for (const pid_t p : descendants_and_self(root)) {
        total += rss_kb(p);
    }
    return total;
}

void Child::kill_all() {
    if (pid_ < 0) {
        return;
    }
    if (!status_) {
        for (const pid_t p : descendants_and_self(pid_)) {
            ::kill(p, SIGKILL);
        }
        int st = 0;
        while (::waitpid(pid_, &st, 0) < 0 && errno == EINTR) {
        }
        status_ = decode(st);
    }
    pid_ = -1;
}

// Kills a child still running at the deadline, so a hung binary fails the metric instead of
// hanging the bench. Unlike polling waitpid, the caller's blocking wait stays exact to the
// microsecond. It signals through a pidfd opened while the child is alive, so a pid reused
// after the reap can never be hit: a signal to a reaped child is simply ESRCH.
class Watchdog {
public:
    static Result<std::unique_ptr<Watchdog>> start(pid_t pid, std::chrono::milliseconds limit) {
        Fd pidfd(static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)));
        if (pidfd.get() < 0) {
            return std::unexpected(errno_text("pidfd_open"));
        }
        return std::unique_ptr<Watchdog>(new Watchdog(std::move(pidfd), limit));
    }

    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

    [[nodiscard]] bool fired() const { return fired_.load(); }

private:
    Watchdog(Fd pidfd, std::chrono::milliseconds limit)
        : pidfd_(std::move(pidfd)), thread_([this, limit](const std::stop_token& stop) {
            std::mutex m;
            std::unique_lock lock(m);
            std::condition_variable_any cv;
            if (!cv.wait_for(lock, stop, limit, [&stop] { return stop.stop_requested(); })) {
                fired_.store(true);
                ::syscall(SYS_pidfd_send_signal, pidfd_.get(), SIGKILL, nullptr, 0);
            }
        }) {}

    Fd pidfd_;
    std::atomic<bool> fired_{false};
    std::jthread thread_; // last: runs once pidfd_ and fired_ exist
};

// Reads a child's output on a thread so a full pipe or pty never blocks the child. Keeps the
// last 64 kB for error messages.
class Drain {
public:
    explicit Drain(int fd) : thread_([this, fd](const std::stop_token& stop) { run(fd, stop); }) {}

    Drain(const Drain&) = delete;
    Drain& operator=(const Drain&) = delete;

    [[nodiscard]] std::string tail() const {
        const std::lock_guard lock(mu_);
        return tail_;
    }

private:
    void run(int fd, const std::stop_token& stop) {
        char buf[4096];
        while (!stop.stop_requested()) {
            pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
            const int r = ::poll(&p, 1, 50);
            if (r == 0 || (r < 0 && errno == EINTR)) {
                continue;
            }
            if (r < 0) {
                return;
            }
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n <= 0) {
                return; // EOF, or EIO on a pty whose child exited
            }
            const std::lock_guard lock(mu_);
            tail_.append(buf, static_cast<size_t>(n));
            if (tail_.size() > 65536) {
                tail_.erase(0, tail_.size() - 65536);
            }
        }
    }

    mutable std::mutex mu_;
    std::string tail_;
    std::jthread thread_;
};

std::string last_lines(std::string_view s, size_t lines) {
    size_t pos = s.size();
    for (size_t i = 0; i < lines && pos > 0; ++i) {
        pos = s.rfind('\n', pos - 1);
        if (pos == std::string_view::npos) {
            return std::string(s);
        }
    }
    return std::string(s.substr(pos));
}

// ---------- fake provider ----------

enum class Scenario { text, subagents };

struct StreamShape {
    int chunks = 200;      // per subagent
    int chunk_bytes = 256; // text per chunk
    std::chrono::milliseconds gap = 10ms;
};

bool send_all(int fd, std::string_view data) {
    while (!data.empty()) {
        const ssize_t n = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        data.remove_prefix(static_cast<size_t>(n));
    }
    return true;
}

struct Request {
    std::string method;
    std::string path;
    std::string body;
};

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

Result<std::string> decode_chunked(std::string_view raw) {
    std::string out;
    while (true) {
        const auto eol = raw.find("\r\n");
        if (eol == std::string_view::npos) {
            return std::unexpected("truncated chunk header");
        }
        size_t size = 0;
        const auto hex = raw.substr(0, eol);
        if (std::from_chars(hex.data(), hex.data() + hex.size(), size, 16).ec != std::errc{}) {
            return std::unexpected("bad chunk size");
        }
        raw.remove_prefix(eol + 2);
        if (size == 0) {
            return out;
        }
        if (raw.size() < size + 2) {
            return std::unexpected("truncated chunk");
        }
        out.append(raw.substr(0, size));
        raw.remove_prefix(size + 2);
    }
}

Result<Request> read_request(int fd) {
    std::string buf;
    char tmp[8192];
    size_t header_end = std::string::npos;
    auto fill = [&]() -> Result<bool> {
        const ssize_t n = ::recv(fd, tmp, sizeof tmp, 0);
        if (n < 0) {
            return std::unexpected(errno_text("recv"));
        }
        buf.append(tmp, static_cast<size_t>(n));
        return n > 0;
    };
    while ((header_end = buf.find("\r\n\r\n")) == std::string::npos) {
        auto more = fill();
        if (!more) {
            return std::unexpected(more.error());
        }
        if (!*more) {
            return std::unexpected("connection closed before headers");
        }
    }
    Request req;
    const std::string_view head(buf.data(), header_end);
    const auto first_eol = head.find("\r\n");
    const auto request_line = head.substr(0, first_eol);
    const auto sp1 = request_line.find(' ');
    const auto sp2 = request_line.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
        return std::unexpected("bad request line");
    }
    req.method = request_line.substr(0, sp1);
    req.path = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string headers = lower(head);
    size_t content_length = 0;
    if (const auto p = headers.find("\r\ncontent-length:"); p != std::string::npos) {
        auto v = std::string_view(headers).substr(p + 17);
        while (!v.empty() && v.front() == ' ') {
            v.remove_prefix(1);
        }
        std::from_chars(v.data(), v.data() + v.size(), content_length);
    }
    const bool chunked = headers.find("transfer-encoding: chunked") != std::string::npos;
    const size_t body_start = header_end + 4;
    if (chunked) {
        while (buf.find("\r\n0\r\n\r\n", body_start - 2) == std::string::npos) {
            auto more = fill();
            if (!more) {
                return std::unexpected(more.error());
            }
            if (!*more) {
                return std::unexpected("connection closed inside chunked body");
            }
        }
        auto body = decode_chunked(std::string_view(buf).substr(body_start));
        if (!body) {
            return std::unexpected(body.error());
        }
        req.body = std::move(*body);
        return req;
    }
    while (buf.size() - body_start < content_length) {
        auto more = fill();
        if (!more) {
            return std::unexpected(more.error());
        }
        if (!*more) {
            return std::unexpected("connection closed inside body");
        }
    }
    req.body = buf.substr(body_start, content_length);
    return req;
}

std::string sse_chunk(std::string_view delta_json, std::string_view finish) {
    return std::format(
        "data: {{\"id\":\"bench\",\"object\":\"chat.completion.chunk\",\"model\":\"{}\","
        "\"choices\":[{{\"index\":0,\"delta\":{},\"finish_reason\":{}}}]}}\n\n",
        kModel,
        delta_json,
        finish);
}

std::string sse_tail(std::string_view finish_reason) {
    return sse_chunk("{}", std::format("\"{}\"", finish_reason)) +
           "data: {\"id\":\"bench\",\"object\":\"chat.completion.chunk\",\"choices\":[],"
           "\"usage\":{\"prompt_tokens\":100,\"completion_tokens\":10,\"total_tokens\":110}}\n\n"
           "data: [DONE]\n\n";
}

constexpr std::string_view kSseHead = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                                      "Cache-Control: no-cache\r\nConnection: close\r\n\r\n";

std::string json_response(int status, std::string_view body) {
    return std::format("HTTP/1.1 {} {}\r\nContent-Type: application/json\r\nContent-Length: {}\r\n"
                       "Connection: close\r\n\r\n{}",
                       status,
                       status == 200 ? "OK" : "Not Found",
                       body.size(),
                       body);
}

std::string completion_json(std::string_view message_json, std::string_view finish) {
    return std::format("{{\"id\":\"bench\",\"object\":\"chat.completion\",\"model\":\"{}\","
                       "\"choices\":[{{\"index\":0,\"message\":{},\"finish_reason\":\"{}\"}}],"
                       "\"usage\":{{\"prompt_tokens\":100,\"completion_tokens\":10,"
                       "\"total_tokens\":110}}}}",
                       kModel,
                       message_json,
                       finish);
}

class FakeProvider {
public:
    static Result<std::unique_ptr<FakeProvider>> start(Scenario scenario, StreamShape shape) {
        Fd sock(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
        if (sock.get() < 0) {
            return std::unexpected(errno_text("socket"));
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(sock.get(), reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
            return std::unexpected(errno_text("bind"));
        }
        if (::listen(sock.get(), 64) != 0) {
            return std::unexpected(errno_text("listen"));
        }
        socklen_t len = sizeof addr;
        if (::getsockname(sock.get(), reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            return std::unexpected(errno_text("getsockname"));
        }
        return std::unique_ptr<FakeProvider>(
            new FakeProvider(std::move(sock), ntohs(addr.sin_port), scenario, shape));
    }

    FakeProvider(const FakeProvider&) = delete;
    FakeProvider& operator=(const FakeProvider&) = delete;

    ~FakeProvider() {
        acceptor_.request_stop();
        acceptor_.join();
        std::vector<Conn> conns;
        {
            const std::lock_guard lock(mu_);
            conns.swap(conns_);
        }
        // Joined without mu_: a connection thread may still need it (note_error).
        for (auto& c : conns) {
            c.thread.request_stop();
        }
    }

    [[nodiscard]] uint16_t port() const { return port_; }

    [[nodiscard]] int subagents_started() const { return sub_started_.load(); }

    [[nodiscard]] int subagents_done() const { return sub_done_.load(); }

    // Subagent replies that were SSE streams sent to the end (a JSON reply does not count).
    [[nodiscard]] int subagents_streamed() const { return sub_streamed_.load(); }

    // The most subagent streams open at the same moment.
    [[nodiscard]] int peak_concurrent_streams() const { return peak_active_.load(); }

    [[nodiscard]] std::string last_error() const {
        const std::lock_guard lock(mu_);
        return last_error_;
    }

private:
    FakeProvider(Fd sock, uint16_t port, Scenario scenario, StreamShape shape)
        : sock_(std::move(sock))
        , port_(port)
        , scenario_(scenario)
        , shape_(shape)
        , acceptor_([this](const std::stop_token& stop) { accept_loop(stop); }) {}

    void accept_loop(const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            pollfd p{.fd = sock_.get(), .events = POLLIN, .revents = 0};
            if (::poll(&p, 1, 50) <= 0) {
                continue;
            }
            const int c = ::accept4(sock_.get(), nullptr, nullptr, SOCK_CLOEXEC);
            if (c < 0) {
                continue;
            }
            timeval tv{.tv_sec = 10, .tv_usec = 0};
            ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            const std::lock_guard lock(mu_);
            // Reap finished connections so a long run holds threads only for live ones.
            std::erase_if(conns_, [](const Conn& k) { return k.done->load(); });
            auto done = std::make_shared<std::atomic<bool>>(false);
            conns_.push_back(
                {.done = done, .thread = std::jthread([this, c, done](const std::stop_token& s) {
                                   {
                                       const Fd conn(c);
                                       serve(conn.get(), s);
                                   }
                                   done->store(true);
                               })});
        }
    }

    void note_error(std::string e) {
        const std::lock_guard lock(mu_);
        last_error_ = std::move(e);
    }

    void serve(int fd, const std::stop_token& stop) {
        auto req = read_request(fd);
        if (!req) {
            note_error(req.error());
            return;
        }
        if (req->method == "GET" && req->path.ends_with("/models")) {
            send_all(fd,
                     json_response(200,
                                   std::format("{{\"object\":\"list\",\"data\":[{{\"id\":\"{}\","
                                               "\"object\":\"model\",\"owned_by\":\"bench\"}}]}}",
                                               kModel)));
            return;
        }
        if (req->method != "POST" || !req->path.ends_with("/chat/completions")) {
            note_error(std::format("unexpected request {} {}", req->method, req->path));
            send_all(fd, json_response(404, R"({"error":{"message":"not found"}})"));
            return;
        }
        const std::string& body = req->body;
        const bool stream = body.find("\"stream\":true") != std::string::npos ||
                            body.find("\"stream\": true") != std::string::npos;
        const bool tool_result = body.find("\"role\":\"tool\"") != std::string::npos ||
                                 body.find("\"role\": \"tool\"") != std::string::npos;
        if (body.find(kJudgeMarker) != std::string::npos) {
            reply_text(fd, stream, R"({"verdict":"met","gaps":[],"progress":true})");
        } else if (body.find(kSubagentMarker) != std::string::npos && !tool_result) {
            reply_subagent(fd, stream, stop);
        } else if (scenario_ == Scenario::subagents && !tool_result && !spawned_.exchange(true)) {
            reply_spawn(fd, stream);
        } else {
            reply_text(fd, stream, "ok");
        }
    }

    static void reply_text(int fd, bool stream, std::string_view text) {
        if (!stream) {
            send_all(fd,
                     json_response(200,
                                   completion_json(std::format("{{\"role\":\"assistant\","
                                                               "\"content\":\"{}\"}}",
                                                               json_escape(text)),
                                                   "stop")));
            return;
        }
        send_all(fd,
                 std::string(kSseHead) +
                     sse_chunk(std::format("{{\"role\":\"assistant\",\"content\":\"{}\"}}",
                                           json_escape(text)),
                               "null") +
                     sse_tail("stop"));
    }

    static std::string task_args(int i) {
        return json_escape(std::format("{{\"role\":\"explore\",\"prompt\":\"{}-{}: report the "
                                       "word ok\"}}",
                                       kSubagentMarker,
                                       i));
    }

    static void reply_spawn(int fd, bool stream) {
        std::string calls;
        for (int i = 0; i < kSubagents; ++i) {
            calls += std::format("{}{{\"index\":{},\"id\":\"call_{}\",\"type\":\"function\","
                                 "\"function\":{{\"name\":\"task\",\"arguments\":\"{}\"}}}}",
                                 i == 0 ? "" : ",",
                                 i,
                                 i,
                                 task_args(i));
        }
        if (!stream) {
            send_all(fd,
                     json_response(200,
                                   completion_json(std::format("{{\"role\":\"assistant\","
                                                               "\"content\":null,"
                                                               "\"tool_calls\":[{}]}}",
                                                               calls),
                                                   "tool_calls")));
            return;
        }
        send_all(fd,
                 std::string(kSseHead) +
                     sse_chunk(std::format("{{\"role\":\"assistant\",\"tool_calls\":[{}]}}", calls),
                               "null") +
                     sse_tail("tool_calls"));
    }

    void reply_subagent(int fd, bool stream, const std::stop_token& stop) {
        sub_started_.fetch_add(1);
        const std::string piece(static_cast<size_t>(shape_.chunk_bytes), 'x');
        if (!stream) {
            std::string all;
            for (int i = 0; i < shape_.chunks; ++i) {
                all += piece + ' ';
            }
            std::this_thread::sleep_for(shape_.gap * shape_.chunks);
            if (send_all(fd,
                         json_response(200,
                                       completion_json(std::format("{{\"role\":\"assistant\","
                                                                   "\"content\":\"{}\"}}",
                                                                   all),
                                                       "stop")))) {
                sub_done_.fetch_add(1);
            }
            return;
        }
        if (!send_all(fd, kSseHead)) {
            return;
        }
        const int now = active_.fetch_add(1) + 1;
        int peak = peak_active_.load();
        while (now > peak && !peak_active_.compare_exchange_weak(peak, now)) {
        }

        struct Leave {
            std::atomic<int>& active;

            ~Leave() { active.fetch_sub(1); }
        } const leave{active_};

        for (int i = 0; i < shape_.chunks; ++i) {
            if (stop.stop_requested() ||
                !send_all(fd, sse_chunk(std::format("{{\"content\":\"{} \"}}", piece), "null"))) {
                return;
            }
            std::this_thread::sleep_for(shape_.gap);
        }
        if (send_all(fd, sse_tail("stop"))) {
            sub_done_.fetch_add(1);
            sub_streamed_.fetch_add(1);
        }
    }

    struct Conn {
        std::shared_ptr<std::atomic<bool>> done;
        std::jthread thread;
    };

    Fd sock_;
    uint16_t port_;
    Scenario scenario_;
    StreamShape shape_;
    std::atomic<bool> spawned_{false};
    std::atomic<int> sub_started_{0};
    std::atomic<int> sub_done_{0};
    std::atomic<int> sub_streamed_{0};
    std::atomic<int> active_{0};
    std::atomic<int> peak_active_{0};
    mutable std::mutex mu_;
    std::string last_error_;
    std::vector<Conn> conns_;
    std::jthread acceptor_; // last: started after every member it uses exists
};

// ---------- the sandbox lol runs in ----------

struct Options {
    std::string lol;
    std::string binary;
    std::vector<std::string> only;
    std::vector<std::string> wrap;
    int runs = 30;
    double slow = 1.0; // timeout multiplier, for valgrind/heaptrack wrappers
    std::string out;
};

// A temp HOME (no user config, no real key) and a git repo for lol to run in.
class Sandbox {
public:
    static Result<Sandbox> make() {
        auto dir = TempDir::make();
        if (!dir) {
            return std::unexpected(dir.error());
        }
        Sandbox sb(std::move(*dir));
        std::error_code ec;
        for (const auto* sub : {"home",
                                "repo/tmp",
                                "xdg/config",
                                "xdg/cache",
                                "xdg/data",
                                "xdg/state",
                                "no-programs"}) {
            std::filesystem::create_directories(sb.root() / sub, ec);
            if (ec) {
                return std::unexpected(std::format("mkdir {}: {}", sub, ec.message()));
            }
        }
        std::FILE* readme = std::fopen((sb.repo() / "README.md").c_str(), "we");
        if (readme == nullptr) {
            return std::unexpected(errno_text("write README.md"));
        }
        std::fputs("# bench fixture\n", readme);
        std::fclose(readme);
        for (const std::vector<std::string>& git :
             {std::vector<std::string>{"git", "init", "-q"},
              std::vector<std::string>{"git", "add", "-A"},
              std::vector<std::string>{"git", "commit", "-qm", "init"}}) {
            auto child = Child::spawn({.argv = git, .env = sb.env(0), .cwd = sb.repo()});
            if (!child) {
                return std::unexpected(child.error());
            }
            auto code = child->wait();
            if (!code || *code != 0) {
                return std::unexpected(std::format("{} failed in the sandbox repo", git.at(1)));
            }
        }
        return sb;
    }

    [[nodiscard]] const std::filesystem::path& root() const { return dir_.path(); }

    [[nodiscard]] std::filesystem::path repo() const { return root() / "repo"; }

    // For what is measured: anything but the fake provider (models.dev) goes to a dead proxy and
    // fails at once, so no sample waits on the internet.
    [[nodiscard]] std::vector<std::string> env(uint16_t port) const {
        auto env = online_env(port);
        for (const auto* offline : {"HTTPS_PROXY=http://127.0.0.1:9",
                                    "HTTP_PROXY=http://127.0.0.1:9",
                                    "NO_PROXY=127.0.0.1,localhost"}) {
            env.emplace_back(offline);
        }
        return env;
    }

    // The same without a program on PATH, so lol has none to wait for.
    [[nodiscard]] std::vector<std::string> env_without_programs(uint16_t port) const {
        auto env = this->env(port);
        env.front() = std::format("PATH={}", (root() / "no-programs").string());
        return env;
    }

    [[nodiscard]] std::vector<std::string> online_env(uint16_t port) const {
        // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing in this process changes the environment
        const char* path = std::getenv("PATH");
        std::vector<std::string> env{
            std::format("PATH={}", path != nullptr ? path : "/usr/bin:/bin"),
            std::format("HOME={}", (root() / "home").string()),
            std::format("XDG_CONFIG_HOME={}", (root() / "xdg/config").string()),
            std::format("XDG_CACHE_HOME={}", (root() / "xdg/cache").string()),
            std::format("XDG_DATA_HOME={}", (root() / "xdg/data").string()),
            std::format("XDG_STATE_HOME={}", (root() / "xdg/state").string()),
            "TERM=xterm-256color",
            "LANG=C.UTF-8",
            "GIT_AUTHOR_NAME=bench",
            "GIT_AUTHOR_EMAIL=bench@example.com",
            "GIT_COMMITTER_NAME=bench",
            "GIT_COMMITTER_EMAIL=bench@example.com",
            "OPENAI_API_KEY=bench-key",
            std::format("OPENAI_BASE_URL=http://127.0.0.1:{}/v1", port),
            "LOL_NO_UPDATE_CHECK=1",
        };
        return env;
    }

private:
    explicit Sandbox(TempDir dir) : dir_(std::move(dir)) {}

    TempDir dir_;
};

std::vector<std::string> command(const Options& o, std::initializer_list<std::string> args) {
    std::vector<std::string> argv = o.wrap;
    argv.push_back(o.lol);
    argv.insert(argv.end(), args);
    return argv;
}

std::chrono::milliseconds scaled(const Options& o, std::chrono::milliseconds base) {
    return std::chrono::milliseconds(
        static_cast<std::chrono::milliseconds::rep>(static_cast<double>(base.count()) * o.slow));
}

// `lol models` fills the probe and model-list caches in the sandbox's HOME, without a turn. Every
// start but a user's very first one is like this; a cold one would measure the models.dev download.
// Without a network models.dev stays uncached, and each start's failed try is in the numbers.
Result<void> warm_up(const Options& o, const Sandbox& sb, uint16_t port) {
    auto child = Child::spawn({.argv = {o.lol, "models"},
                               .env = sb.online_env(port),
                               .cwd = sb.repo(),
                               .out = Output::pipe});
    if (!child) {
        return std::unexpected(child.error());
    }
    const Drain drain(child->out_fd());
    auto code = child->wait_for(60000ms);
    if (!code) {
        return std::unexpected(std::format("`lol models` did not finish: {}", code.error()));
    }
    if (*code != 0) {
        return std::unexpected(std::format(
            "`lol models` exited {}; output:\n{}", *code, last_lines(drain.tail(), 20)));
    }
    return {};
}

// ---------- metrics ----------

Result<double> measure_startup(const Options& o) {
    auto sb = Sandbox::make();
    if (!sb) {
        return std::unexpected(sb.error());
    }
    std::vector<double> samples;
    const int warmup = 3;
    for (int i = 0; i < o.runs + warmup; ++i) {
        const auto t0 = Clock::now();
        auto child =
            Child::spawn({.argv = command(o, {"-v"}), .env = sb->env(0), .cwd = sb->repo()});
        if (!child) {
            return std::unexpected(child.error());
        }
        auto watchdog = Watchdog::start(child->pid(), scaled(o, 5000ms));
        if (!watchdog) {
            return std::unexpected(watchdog.error());
        }
        auto code = child->wait();
        const bool hung = (*watchdog)->fired();
        watchdog->reset();
        const auto t1 = Clock::now();
        if (!code) {
            return std::unexpected(code.error());
        }
        if (hung) {
            return std::unexpected(
                std::format("`lol -v` still running after {} ms", scaled(o, 5000ms).count()));
        }
        if (*code != 0) {
            return std::unexpected(std::format("`lol -v` exited {}", *code));
        }
        if (i >= warmup) {
            samples.push_back(ms_between(t0, t1));
        }
    }
    return median(samples);
}

// Peak RSS of one `lol -v` after warm runs: what lol maps and allocates before doing anything
// (static data, the allocator's first arenas). Reported, not budgeted: a jump in it is a new static
// cost.
Result<double> measure_startup_rss(const Options& o) {
    auto sb = Sandbox::make();
    if (!sb) {
        return std::unexpected(sb.error());
    }
    long peak = 0;
    for (int i = 0; i < 3; ++i) {
        auto child =
            Child::spawn({.argv = command(o, {"-v"}), .env = sb->env(0), .cwd = sb->repo()});
        if (!child) {
            return std::unexpected(child.error());
        }
        auto watchdog = Watchdog::start(child->pid(), scaled(o, 5000ms));
        if (!watchdog) {
            return std::unexpected(watchdog.error());
        }
        auto code = child->wait();
        if (!code || *code != 0 || (*watchdog)->fired()) {
            return std::unexpected("`lol -v` failed while measuring its peak RSS");
        }
        peak = child->max_rss_kib();
    }
    return static_cast<double>(peak) / 1024.0;
}

Result<double> measure_binary(const Options& o) {
    struct stat st{};
    if (::stat(o.binary.c_str(), &st) != 0) {
        return std::unexpected(errno_text("stat " + o.binary));
    }
    return static_cast<double>(st.st_size) / (1024.0 * 1024.0);
}

Result<double> measure_idle_rss(const Options& o) {
    auto provider = FakeProvider::start(Scenario::text, {});
    if (!provider) {
        return std::unexpected(provider.error());
    }
    auto sb = Sandbox::make();
    if (!sb) {
        return std::unexpected(sb.error());
    }
    if (auto warm = warm_up(o, *sb, (*provider)->port()); !warm) {
        return std::unexpected(warm.error());
    }
    auto child = Child::spawn({.argv = command(o, {"-m", std::string(kModel)}),
                               .env = sb->env((*provider)->port()),
                               .cwd = sb->repo(),
                               .out = Output::pty});
    if (!child) {
        return std::unexpected(child.error());
    }
    const Drain drain(child->out_fd());
    std::this_thread::sleep_for(scaled(o, 2000ms));
    if (!child->running()) {
        return std::unexpected(std::format("the REPL exited during the idle wait; output:\n{}",
                                           last_lines(drain.tail(), 20)));
    }
    const long kb = tree_rss_kb(child->pid());
    if (::write(child->out_fd(), "/exit\r", 6) != 6) {
        return std::unexpected(errno_text("write /exit to the pty"));
    }
    auto code = child->wait_for(scaled(o, 5000ms));
    if (!code) {
        return std::unexpected(std::format("`/exit` did not end the REPL ({}); output:\n{}",
                                           code.error(),
                                           last_lines(drain.tail(), 20)));
    }
    if (*code != 0) {
        return std::unexpected(std::format(
            "the REPL exited {} after /exit; output:\n{}", *code, last_lines(drain.tail(), 20)));
    }
    return static_cast<double>(kb) / 1024.0;
}

Result<double> measure_stream_rss(const Options& o) {
    auto provider = FakeProvider::start(Scenario::subagents, {});
    if (!provider) {
        return std::unexpected(provider.error());
    }
    auto sb = Sandbox::make();
    if (!sb) {
        return std::unexpected(sb.error());
    }
    if (auto warm = warm_up(o, *sb, (*provider)->port()); !warm) {
        return std::unexpected(warm.error());
    }
    auto child = Child::spawn({.argv = command(o,
                                               {"-p",
                                                "--json",
                                                "-m",
                                                std::string(kModel),
                                                "split the survey across six explore agents"}),
                               .env = sb->env((*provider)->port()),
                               .cwd = sb->repo(),
                               .out = Output::pipe});
    if (!child) {
        return std::unexpected(child.error());
    }
    const Drain drain(child->out_fd());
    long peak_kb = 0;
    const auto deadline = Clock::now() + scaled(o, 60000ms);
    while (child->running() && Clock::now() < deadline) {
        peak_kb = std::max(peak_kb, tree_rss_kb(child->pid()));
        std::this_thread::sleep_for(5ms);
    }
    auto code = child->wait_for(0ms);
    const auto& p = **provider;
    // The budget is for six subagents streaming at once: six replies one after another, or as
    // plain JSON, are a different (lighter) load and do not count.
    if (p.subagents_streamed() < kSubagents || p.peak_concurrent_streams() < kSubagents) {
        return std::unexpected(std::format("{} of {} subagents streamed to the end, at most {} at "
                                           "once (started {}, finished {}); lol {}; provider: {}; "
                                           "output:\n{}",
                                           p.subagents_streamed(),
                                           kSubagents,
                                           p.peak_concurrent_streams(),
                                           p.subagents_started(),
                                           p.subagents_done(),
                                           code ? std::format("exited {}", *code) : code.error(),
                                           p.last_error(),
                                           last_lines(drain.tail(), 20)));
    }
    if (!code) {
        return std::unexpected(std::format("`lol -p` did not finish: {}", code.error()));
    }
    if (*code != 0) {
        return std::unexpected(
            std::format("`lol -p` exited {}; output:\n{}", *code, last_lines(drain.tail(), 20)));
    }
    return static_cast<double>(peak_kb) / 1024.0;
}

// The value of the top-level "t" key of one JSON object line, if it is a string. Nested
// objects and strings are skipped, so {"t":"done","detail":{"t":"text"}} yields "done".
std::optional<std::string_view> top_level_t(std::string_view line) {
    size_t i = line.find_first_not_of(" \t\r");
    if (i == std::string_view::npos || line[i] != '{') {
        return std::nullopt; // the root must be an object, not an array holding one
    }
    int depth = 0;
    bool expect_key = false;
    std::string_view key;
    for (; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '"') {
            size_t j = i + 1;
            while (j < line.size() && line[j] != '"') {
                j += line[j] == '\\' ? 2 : 1;
            }
            if (j >= line.size()) {
                return std::nullopt;
            }
            const auto str = line.substr(i + 1, j - i - 1);
            if (depth == 1 && expect_key) {
                key = str;
            } else if (depth == 1 && key == "t") {
                return str;
            }
            i = j;
        } else if (c == '{' || c == '[') {
            ++depth;
            expect_key = depth == 1 && c == '{';
        } else if (c == '}' || c == ']') {
            --depth;
        } else if (c == ':' && depth == 1) {
            expect_key = false;
        } else if (c == ',' && depth == 1) {
            expect_key = true;
            key = {};
        }
    }
    return std::nullopt;
}

// Scans only the complete lines that arrived since the last call; keeps a bounded tail.
class EventScanner {
public:
    // Feeds bytes; true once a line whose top-level "t" is "text" has been seen.
    bool feed(std::string_view bytes) {
        pending_.append(bytes);
        size_t start = 0;
        for (size_t eol; (eol = pending_.find('\n', start)) != std::string::npos; start = eol + 1) {
            if (top_level_t(std::string_view(pending_).substr(start, eol - start)) == "text") {
                found_ = true;
            }
        }
        tail_.append(pending_, 0, start);
        if (tail_.size() > 16384) {
            tail_.erase(0, tail_.size() - 16384);
        }
        pending_.erase(0, start);
        if (pending_.size() > (1U << 20)) {
            pending_.clear(); // one line over 1 MiB is not an event this bench waits for
        }
        return found_;
    }

    [[nodiscard]] std::string tail() const { return tail_ + pending_; }

private:
    std::string pending_;
    std::string tail_;
    bool found_ = false;
};

// Spawn → first text event on stdout. Reads in this thread so the timestamp is the read itself.
Result<double>
first_token_once(const Options& o, const Sandbox& sb, const std::vector<std::string>& env) {
    const auto t0 = Clock::now();
    auto child = Child::spawn(
        {.argv = command(o, {"-p", "--json", "-m", std::string(kModel), "reply with the word ok"}),
         .env = env,
         .cwd = sb.repo(),
         .out = Output::pipe});
    if (!child) {
        return std::unexpected(child.error());
    }
    EventScanner scanner;
    const auto deadline = t0 + scaled(o, 10000ms);
    char buf[4096];
    while (Clock::now() < deadline) {
        pollfd p{.fd = child->out_fd(), .events = POLLIN, .revents = 0};
        if (::poll(&p, 1, 20) <= 0) {
            continue;
        }
        const ssize_t n = ::read(child->out_fd(), buf, sizeof buf);
        if (n <= 0) {
            break;
        }
        const auto t1 = Clock::now();
        if (scanner.feed(std::string_view(buf, static_cast<size_t>(n)))) {
            const Drain rest(child->out_fd());
            auto code = child->wait_for(scaled(o, 10000ms));
            if (!code) {
                return std::unexpected(std::format("`lol -p` did not finish: {}", code.error()));
            }
            if (*code != 0) {
                return std::unexpected(std::format("`lol -p` exited {}", *code));
            }
            return ms_between(t0, t1);
        }
    }
    return std::unexpected(std::format("no {{\"t\":\"text\"}} event on stdout; output:\n{}",
                                       last_lines(scanner.tail(), 20)));
}

// `programs`: whether lol finds git on PATH.
Result<double> first_token(const Options& o, bool programs) {
    auto provider = FakeProvider::start(Scenario::text, {});
    if (!provider) {
        return std::unexpected(provider.error());
    }
    auto sb = Sandbox::make();
    if (!sb) {
        return std::unexpected(sb.error());
    }
    if (auto warm = warm_up(o, *sb, (*provider)->port()); !warm) {
        return std::unexpected(warm.error());
    }
    const auto env =
        programs ? sb->env((*provider)->port()) : sb->env_without_programs((*provider)->port());
    const int warmup = 2; // page cache, as in measure_startup
    const int runs = std::max(3, o.runs / 3);
    std::vector<double> samples;
    for (int i = 0; i < runs + warmup; ++i) {
        auto ms = first_token_once(o, *sb, env);
        if (!ms) {
            return std::unexpected(ms.error());
        }
        if (i >= warmup) {
            samples.push_back(*ms);
        }
    }
    return median(samples);
}

// The median of up to 5 runs: one sample of a threaded process's RSS moves by 5 % or more, and an
// outlier recorded as the baseline would make every later run look like a regression.
template <Result<double> (*Measure)(const Options&)>
Result<double> median_of(const Options& o) {
    std::vector<double> samples;
    for (int i = 0; i < std::min(o.runs, 5); ++i) {
        auto v = Measure(o);
        if (!v) {
            return v;
        }
        samples.push_back(*v);
    }
    return median(samples);
}

Result<double> measure_first_token(const Options& o) {
    return first_token(o, false);
}

Result<double> measure_first_token_repo(const Options& o) {
    return first_token(o, true);
}

struct Metric {
    std::string_view name;
    Result<double> (*measure)(const Options&);
};

constexpr Metric kMetrics[] = {
    {"startup_ms", measure_startup},
    {"startup_rss_mb", measure_startup_rss},
    {"binary_mb", measure_binary},
    {"idle_rss_mb", median_of<measure_idle_rss>},
    {"stream_rss_mb", median_of<measure_stream_rss>},
    {"first_token_ms", measure_first_token},
    {"first_token_repo_ms", measure_first_token_repo},
};

// ---------- JSON in (a flat reader: objects, numbers and strings, keys joined with '.') ----------

struct Flat {
    std::map<std::string, double> numbers;
    std::map<std::string, std::string> strings;
};

class FlatJson {
public:
    static Result<Flat> parse(std::string_view text) {
        FlatJson p(text);
        Flat out;
        if (auto r = p.object("", out); !r) {
            return std::unexpected(r.error());
        }
        p.ws();
        if (p.pos_ != text.size()) {
            return std::unexpected(p.where("trailing characters"));
        }
        return out;
    }

private:
    explicit FlatJson(std::string_view s) : s_(s) {}

    void ws() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_])) != 0) {
            ++pos_;
        }
    }

    [[nodiscard]] std::string where(std::string_view what) const {
        return std::format("{} at offset {}", what, pos_);
    }

    Result<std::string> string() {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            return std::unexpected(where("expected a string"));
        }
        const auto end = s_.find('"', pos_ + 1);
        if (end == std::string_view::npos) {
            return std::unexpected(where("unterminated string"));
        }
        std::string out(s_.substr(pos_ + 1, end - pos_ - 1));
        if (out.find('\\') != std::string::npos) {
            return std::unexpected(where("escapes are not supported"));
        }
        pos_ = end + 1;
        return out;
    }

    Result<void> object(const std::string& prefix, Flat& out) {
        ws();
        if (pos_ >= s_.size() || s_[pos_] != '{') {
            return std::unexpected(where("expected '{'"));
        }
        ++pos_;
        ws();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return {};
        }
        while (true) {
            ws();
            auto key = string();
            if (!key) {
                return std::unexpected(key.error());
            }
            ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                return std::unexpected(where("expected ':'"));
            }
            ++pos_;
            ws();
            const std::string full = prefix.empty() ? *key : prefix + "." + *key;
            if (pos_ < s_.size() && s_[pos_] == '{') {
                if (auto r = object(full, out); !r) {
                    return r;
                }
            } else if (pos_ < s_.size() && s_[pos_] == '"') {
                auto text = string();
                if (!text) {
                    return std::unexpected(text.error());
                }
                out.strings[full] = std::move(*text);
            } else {
                double v = 0;
                const auto* begin = s_.data() + pos_;
                const auto [ptr, ec] = std::from_chars(begin, s_.data() + s_.size(), v);
                if (ec != std::errc{}) {
                    return std::unexpected(where("expected a number"));
                }
                pos_ += static_cast<size_t>(ptr - begin);
                out.numbers[full] = v;
            }
            ws();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return {};
            }
            return std::unexpected(where("expected ',' or '}'"));
        }
    }

    std::string_view s_;
    size_t pos_ = 0;
};

Result<Flat> read_json(const std::string& path) {
    std::ifstream f(path);
    if (!f) {
        return std::unexpected(errno_text("open " + path));
    }
    std::ostringstream text;
    if (!(text << f.rdbuf())) { // a directory opens, and fails only here
        return std::unexpected(std::format("{}: unreadable or empty", path));
    }
    auto parsed = FlatJson::parse(text.view());
    if (!parsed) {
        return std::unexpected(std::format("{}: {}", path, parsed.error()));
    }
    return parsed;
}

// ---------- commands ----------

// The number `text` is, all of it; `none` for anything else, which no flag takes.
template <typename Number>
Number number(const std::string& text, Number none) {
    Number out = none;
    const auto* const end = text.data() + text.size();
    const auto [at, ec] = std::from_chars(text.data(), end, out);
    if (ec != std::errc{} || at != end) {
        return none;
    }
    if constexpr (std::is_floating_point_v<Number>) {
        return std::isfinite(out) ? out : none; // "nan" and "inf" parse
    }
    return out;
}

int usage() {
    std::println(stderr,
                 "usage: lol-bench run --lol <path> [--binary <path>] [--only a,b] [--runs N]\n"
                 "                     [--wrap \"<cmd …>\"] [--slow F] [--out <file>]\n"
                 "       lol-bench compare --results <f> --baseline <f> --budgets <f> "
                 "[--tolerance 0.20]\n"
                 "                         [--ungraded <metric>:<why>,…] [--limits <file.md>]");
    return 2;
}

std::vector<std::string> split(std::string_view s, char sep) {
    std::vector<std::string> out;
    while (!s.empty()) {
        const auto p = s.find(sep);
        if (p != 0) {
            out.emplace_back(s.substr(0, p));
        }
        if (p == std::string_view::npos) {
            break;
        }
        s.remove_prefix(p + 1);
    }
    return out;
}

Result<std::map<std::string, std::string>> flags(std::span<char*> args) {
    std::map<std::string, std::string> out;
    for (size_t i = 0; i < args.size(); i += 2) {
        const std::string_view key = args[i];
        if (!key.starts_with("--") || i + 1 >= args.size()) {
            return std::unexpected(std::format("bad argument: {}", key));
        }
        out[std::string(key.substr(2))] = args[i + 1];
    }
    return out;
}

// The value of the first `<key><sep>…` line of a file, without quotes or backslashes: it goes into
// a JSON string as it is. Empty: no such line.
std::string value_in(const char* file, std::string_view key) {
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        if (!line.starts_with(key)) {
            continue;
        }
        line.erase(0, key.size());
        std::erase_if(line, [](char c) { return c == '"' || c == '\\'; });
        const auto from = line.find_first_not_of("\t :=");
        return from == std::string::npos ? std::string{} : line.substr(from);
    }
    return {};
}

// What the numbers were measured on: "<cpu>, <n> cores, <system>". No host name: the results are
// published. An arm64 kernel names no model, there it is the architecture.
std::string machine() {
    auto cpu = value_in("/proc/cpuinfo", "model name");
    auto system = value_in("/etc/os-release", "PRETTY_NAME");
    if (utsname host{}; ::uname(&host) == 0) { // a Mac has neither file: "Darwin 25.1.0"
        cpu = cpu.empty() ? std::string(std::string_view(host.machine)) : cpu;
        system = system.empty() ? std::format("{} {}",
                                              std::string_view(host.sysname),
                                              std::string_view(host.release))
                                : system;
    }
    return std::format("{}, {} cores, {}", cpu, std::thread::hardware_concurrency(), system);
}

int run(std::span<char*> args) {
    auto f = flags(args);
    if (!f || !f->contains("lol")) {
        return usage();
    }
    Options o;
    std::error_code ec;
    // Absolute: lol runs with the sandbox repo as cwd, and may sit behind a --wrap command.
    o.lol = std::filesystem::absolute(f->at("lol"), ec).string();
    if (ec) {
        std::println(stderr, "lol-bench: --lol {}: {}", f->at("lol"), ec.message());
        return 2;
    }
    o.binary = f->contains("binary") ? f->at("binary") : o.lol;
    o.out = f->contains("out") ? f->at("out") : "";
    if (f->contains("only")) {
        o.only = split(f->at("only"), ',');
    }
    if (f->contains("wrap")) {
        o.wrap = split(f->at("wrap"), ' ');
    }
    if (f->contains("runs")) {
        o.runs = number(f->at("runs"), 0);
    }
    if (f->contains("slow")) {
        o.slow = number(f->at("slow"), 0.0);
    }
    if (o.runs < 1 || o.slow <= 0 || o.slow > 1000) { // scaled() must fit its milliseconds
        return usage();
    }
    for (const auto& name : o.only) {
        if (std::ranges::none_of(kMetrics, [&](const Metric& m) { return m.name == name; })) {
            std::println(stderr, "lol-bench: unknown metric {}", name);
            return 2;
        }
    }
    const auto on = machine();
    std::println(stderr, "lol-bench: on {}", on);
    std::string json = std::format("{{\n  \"machine\": \"{}\"", on);
    bool failed = false;
    for (const auto& m : kMetrics) {
        if (!o.only.empty() && std::ranges::find(o.only, m.name) == o.only.end()) {
            continue;
        }
        auto v = m.measure(o);
        if (!v) {
            std::println(stderr, "lol-bench: {}: {}", m.name, v.error());
            failed = true;
            continue;
        }
        std::println(stderr, "lol-bench: {:<15} {:10.3f}", m.name, *v);
        json += std::format(",\n  \"{}\": {:.3f}", m.name, *v);
    }
    json += "\n}\n";
    if (!o.out.empty()) {
        std::FILE* out = std::fopen(o.out.c_str(), "we");
        if (out == nullptr) {
            std::println(stderr, "lol-bench: {}", errno_text("write " + o.out));
            return 1;
        }
        std::fputs(json.c_str(), out);
        std::fclose(out);
    } else {
        std::fputs(json.c_str(), stdout);
    }
    return failed ? 1 : 0;
}

// Fails when a metric is missing, over its absolute budget, has no baseline, or regressed more
// than `tolerance` against the baseline. `min_delta` per metric is the noise floor: a regression
// must also exceed it in absolute terms (0.3 ms of jitter on a 1 ms startup is not a regression).
// The metrics a `## Limits` section of a markdown file names with a number: a line that holds the
// metric's key in backticks and a digit. Such a metric over its budget is a known limit, not red.
std::vector<std::string> known_limits(const std::string& path) {
    std::ifstream in(path);
    std::vector<std::string> lines;
    bool inside = false;
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with("## ")) {
            inside = line == "## Limits";
            continue;
        }
        if (inside && std::ranges::any_of(line, [](char c) { return c >= '0' && c <= '9'; })) {
            lines.push_back(line);
        }
    }
    return lines;
}

bool names_metric(const std::vector<std::string>& limits, const std::string& metric) {
    const std::string key = "`" + metric + "`";
    return std::ranges::any_of(limits, [&](const std::string& l) { return l.contains(key); });
}

int compare(std::span<char*> args) {
    auto f = flags(args);
    if (!f || !f->contains("results") || !f->contains("baseline") || !f->contains("budgets")) {
        return usage();
    }
    const double tolerance = f->contains("tolerance") ? number(f->at("tolerance"), -1.0) : 0.20;
    if (tolerance < 0) {
        return usage();
    }
    auto results = read_json(f->at("results"));
    auto baseline = read_json(f->at("baseline"));
    auto budgets = read_json(f->at("budgets"));
    for (const auto* r : {&results, &baseline, &budgets}) {
        if (!*r) {
            std::println(stderr, "lol-bench: {}", r->error());
            return 1;
        }
    }
    // <metric>:<why>: reported, never graded (bench/run.sh: the size of a glibc build).
    std::map<std::string, std::string> ungraded;
    if (f->contains("ungraded")) {
        for (const auto& item : split(f->at("ungraded"), ',')) {
            const auto colon = item.find(':');
            if (colon == std::string::npos || colon == 0) {
                return usage();
            }
            ungraded[item.substr(0, colon)] = item.substr(colon + 1);
        }
    }
    std::vector<std::string> limits;
    if (f->contains("limits")) {
        if (!std::filesystem::is_regular_file(f->at("limits"))) {
            std::println(stderr, "lol-bench: no limits file {}", f->at("limits"));
            return 1;
        }
        limits = known_limits(f->at("limits"));
    }
    // A timing of another machine is no baseline: a slower computer is not a regression.
    const bool elsewhere = results->strings["machine"] != baseline->strings["machine"];
    int failures = 0;
    int checked = 0;
    std::println("{:<15} {:>10} {:>10} {:>8} {:>10}  {}",
                 "metric",
                 "result",
                 "baseline",
                 "delta",
                 "budget",
                 "verdict");
    for (const auto& [key, budget] : budgets->numbers) {
        if (!key.ends_with(".budget")) {
            continue;
        }
        const std::string name = key.substr(0, key.size() - 7);
        const auto min_delta = budgets->numbers.contains(name + ".min_delta")
                                   ? budgets->numbers.at(name + ".min_delta")
                                   : 0.0;
        ++checked;
        if (!results->numbers.contains(name)) {
            std::println("{:<15} {:>10} {:>10} {:>8} {:>10.3f}  FAIL: not measured",
                         name,
                         "-",
                         "-",
                         "-",
                         budget);
            ++failures;
            continue;
        }
        const double v = results->numbers.at(name);
        if (!baseline->numbers.contains(name)) {
            std::println("{:<15} {:>10.3f} {:>10} {:>8} {:>10.3f}  FAIL: no baseline, could not "
                         "compare (record one: bench/run.sh --record)",
                         name,
                         v,
                         "-",
                         "-",
                         budget);
            ++failures;
            continue;
        }
        const double base = baseline->numbers.at(name);
        const double delta = base > 0 ? (v - base) / base : 0.0;
        // Both checks always run: a metric over its budget can still regress further.
        const bool over = v > budget;
        const bool comparable = !elsewhere || !name.ends_with("_ms");
        const bool regressed = comparable && v > base * (1.0 + tolerance) && v - base > min_delta;
        const bool known = over && names_metric(limits, name);
        std::string verdict = comparable ? "ok" : "ok: the baseline is another machine's";
        if (const auto u = ungraded.find(name); u != ungraded.end()) {
            verdict = std::format("{}, not graded", u->second);
        } else {
            std::vector<std::string> fails;
            if (over && !known) {
                fails.emplace_back("over budget");
            }
            if (regressed) {
                fails.push_back(std::format("regressed > {:.0f}%", tolerance * 100));
            }
            if (!fails.empty()) {
                ++failures;
                verdict = "FAIL: " + fails.front();
                if (fails.size() > 1) {
                    verdict += "; " + fails.back();
                }
            }
            if (known) {
                verdict += fails.empty() ? ": over budget, a known limit (§ Limits)"
                                         : "; over budget, a known limit (§ Limits)";
            }
        }
        std::println("{:<15} {:>10.3f} {:>10.3f} {:>+7.1f}% {:>10.3f}  {}",
                     name,
                     v,
                     base,
                     delta * 100,
                     budget,
                     verdict);
    }
    if (checked == 0) {
        std::println(stderr,
                     "lol-bench: no budgets in {}: nothing compared is never green",
                     f->at("budgets"));
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    const std::span<char*> args(argv, static_cast<size_t>(argc));
    if (args.size() < 2) {
        return usage();
    }
    const std::string_view cmd = args[1];
    if (cmd == "run") {
        return run(args.subspan(2));
    }
    if (cmd == "compare") {
        return compare(args.subspan(2));
    }
    return usage();
}
